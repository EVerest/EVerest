# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""TLS connections to the CSMS with the security policies of OCA's Security Operations Guide.

The PKI of the CSMS is created for every test, so that the tests can choose the curves and no private keys are needed
in the repository.
"""

import asyncio
import ssl
import subprocess
from copy import deepcopy
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from ipaddress import ip_address
from pathlib import Path
from unittest.mock import ANY, call as mock_call

import pytest
import pytest_asyncio
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID
from ocpp.routing import on
from ocpp.v201 import call, call_result
from ocpp.v201.datatypes import ComponentType, GetVariableDataType, SetVariableDataType, VariableType
from ocpp.v201.enums import Action

from everest.testing.core_utils._configuration.everest_configuration_strategies.everest_configuration_strategy import (
    EverestConfigAdjustmentStrategy,
)
from everest.testing.core_utils._configuration.libocpp_configuration_helper import (
    GenericOCPP2XConfigAdjustment,
    OCPP2XConfigVariableIdentifier,
    _OCPP2XNetworkConnectionProfileAdjustment,
)
from everest.testing.ocpp_utils.central_system import LocalCentralSystem, inject_csms_v201_mock

TLS12_2020 = "OCPP-TLS12-2020"
TLS12_2025 = "OCPP-TLS12-2025"
TLS13_2025 = "OCPP-TLS13-2025"
PQC_2026 = "OCPP-PQC-2026"

SECURITY_PROFILE_2 = _OCPP2XNetworkConnectionProfileAdjustment(None, None, 2)
SECURITY_PROFILE_3 = _OCPP2XNetworkConnectionProfileAdjustment(None, None, 3)
# The station needs a country name for its CSR, which the default configuration lacks
COUNTRY_NAME = GenericOCPP2XConfigAdjustment(
    [(OCPP2XConfigVariableIdentifier("ISO15118Ctrlr", "ISO15118CtrlrCountryName"), "DE")]
)


@dataclass
class CsmsPki:
    """Curves of the CSMS server certificate and its root, and the newest TLS version of the CSMS"""

    leaf: ec.EllipticCurve = ec.SECP384R1()
    root: ec.EllipticCurve = ec.SECP384R1()
    maximum_version: ssl.TLSVersion = ssl.TLSVersion.TLSv1_3


@dataclass
class EvseSecurityOptions(EverestConfigAdjustmentStrategy):
    options: dict

    def adjust_everest_configuration(self, everest_config: dict) -> dict:
        config = deepcopy(everest_config)
        config["active_modules"]["evse_security"]["config_module"].update(self.options)
        return config


def create_certificate(name, curve, issuer_name=None, issuer_key=None):
    key = ec.generate_private_key(curve)
    subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, name)])
    now = datetime.now(timezone.utc)
    builder = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(issuer_name or subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - timedelta(hours=1))
        .not_valid_after(now + timedelta(days=1))
        .add_extension(x509.BasicConstraints(ca=issuer_key is None, path_length=None), critical=True)
    )
    if issuer_key is not None:
        builder = builder.add_extension(
            x509.SubjectAlternativeName([x509.IPAddress(ip_address(name))]), critical=False
        ).add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
    return builder.sign(issuer_key or key, hashes.SHA384()), key


@pytest.fixture
def csms_pki(request) -> CsmsPki:
    return getattr(request, "param", CsmsPki())


@pytest.fixture
def csms_root_file(tmp_path) -> Path:
    return tmp_path / "csms_root.pem"


@pytest.fixture
def csms_ssl_context(csms_pki, csms_root_file, tmp_path) -> ssl.SSLContext:
    root, root_key = create_certificate("CSMS Root", csms_pki.root)
    leaf, leaf_key = create_certificate("127.0.0.1", csms_pki.leaf, root.subject, root_key)
    csms_root_file.write_bytes(root.public_bytes(serialization.Encoding.PEM))
    server_file = tmp_path / "csms_server.pem"
    server_file.write_bytes(
        leaf_key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()
        )
        + leaf.public_bytes(serialization.Encoding.PEM)
    )
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(server_file)
    context.maximum_version = csms_pki.maximum_version
    return context


@pytest.fixture
def everest_config_strategies(everest_config_strategies, csms_root_file) -> list:
    return [*everest_config_strategies, EvseSecurityOptions({"csms_ca_bundle": str(csms_root_file)})]


@pytest_asyncio.fixture
async def central_system(test_config, csms_ssl_context, ocpp_version):
    csms = LocalCentralSystem(test_config.charge_point_info.charge_point_id, ocpp_version=ocpp_version)
    csms.mock = inject_csms_v201_mock(csms)
    async with csms.start(csms_ssl_context):
        yield csms


def policy_variable(name):
    return {
        "component": ComponentType(name="SecurityCtrlr"),
        "variable": VariableType(name=name, instance="CSMSWebSocketConnection"),
    }


async def set_policy(charge_point, policy) -> str:
    response = await charge_point.call(
        call.SetVariables([SetVariableDataType(attribute_value=policy, **policy_variable("SecurityPolicy"))])
    )
    return response.set_variable_result[0]["attribute_status"]


async def get_policies(charge_point) -> tuple[str, str]:
    """Returns the requested and the active policy"""
    response = await charge_point.call(
        call.GetVariables(
            [
                GetVariableDataType(**policy_variable("SecurityPolicy")),
                GetVariableDataType(**policy_variable("ActiveCSMSSecurityPolicy")),
            ]
        )
    )
    return tuple(result["attribute_value"] for result in response.get_variable_result)


async def wait_for_event(csms, event_type, policy):
    expected = mock_call(timestamp=ANY, type=event_type, tech_info=policy)
    async with asyncio.timeout(60):
        while expected not in csms.mock.on_security_event_notification.mock_calls:
            await asyncio.sleep(0.1)


def policy_events(csms) -> list[str]:
    calls = csms.mock.on_security_event_notification.mock_calls
    return [c.kwargs["type"] for c in calls if c.kwargs["type"].startswith("SecurityPolicy")]


def tls_version(charge_point) -> str:
    return charge_point._connection.transport.get_extra_info("ssl_object").version()


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.everest_core_config("everest-config-ocpp201.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(SECURITY_PROFILE_2)
class TestSecurityPolicy:
    @pytest.mark.parametrize("policy", [TLS12_2025, TLS13_2025])
    async def test_switch(self, central_system, charge_point, test_controller, policy):
        """The station reconnects with the requested policy, and keeps it after a restart"""
        assert await get_policies(charge_point) == (TLS12_2020, TLS12_2020)
        assert await set_policy(charge_point, policy) == "Accepted"

        await wait_for_event(central_system, "SecurityPolicyUpdated", policy)
        charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=False)
        assert await get_policies(charge_point) == (policy, policy)

        test_controller.stop()
        test_controller.start()
        charge_point = await central_system.wait_for_chargepoint()
        assert await get_policies(charge_point) == (policy, policy)
        assert policy_events(central_system) == ["SecurityPolicyUpdated"]

    @pytest.mark.parametrize("csms_pki", [CsmsPki(maximum_version=ssl.TLSVersion.TLSv1_2)], indirect=True, ids=["Tls12"])
    async def test_fallback(self, central_system, charge_point):
        """The station restores the previous policy if the CSMS does not support the requested one"""
        assert await set_policy(charge_point, TLS13_2025) == "Accepted"

        await wait_for_event(central_system, "SecurityPolicyUpdateFailed", TLS13_2025)
        charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=False)
        assert tls_version(charge_point) == "TLSv1.2"
        assert await get_policies(charge_point) == (TLS12_2020, TLS12_2020)
        assert policy_events(central_system) == ["SecurityPolicyUpdateFailed"]

    async def test_unknown_policy_is_rejected(self, charge_point):
        assert await set_policy(charge_point, "OCPP-TLS11-2010") == "Rejected"
        assert await get_policies(charge_point) == (TLS12_2020, TLS12_2020)

    @pytest.mark.ocpp_config_adaptions(
        SECURITY_PROFILE_2,
        GenericOCPP2XConfigAdjustment(
            [(OCPP2XConfigVariableIdentifier("SecurityCtrlr", "SecurityPolicyCSMSWebSocketConnection"), TLS13_2025)]
        ),
    )
    async def test_pending_change_is_resumed_at_startup(self, central_system, charge_point):
        await wait_for_event(central_system, "SecurityPolicyUpdated", TLS13_2025)
        assert tls_version(charge_point) == "TLSv1.3"
        assert await get_policies(charge_point) == (TLS13_2025, TLS13_2025)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.everest_core_config("everest-config-ocpp201.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(SECURITY_PROFILE_2)
@pytest.mark.parametrize(
    "csms_pki",
    [
        CsmsPki(),
        CsmsPki(leaf=ec.SECP256R1(), root=ec.SECP256R1()),
        CsmsPki(leaf=ec.SECP384R1(), root=ec.SECP256R1()),
    ],
    indirect=True,
    ids=["P384", "P256", "P384-under-P256-root"],
)
class TestCsmsCurves:
    async def test_every_chain_is_accepted(self, charge_point):
        assert await get_policies(charge_point) == (TLS12_2020, TLS12_2020)

    @pytest.mark.everest_config_adaptions(EvseSecurityOptions({"csms_prefer_p256": True}))
    async def test_every_chain_is_accepted_when_p256_is_preferred(self, charge_point):
        assert await get_policies(charge_point) == (TLS12_2020, TLS12_2020)


def openssl(*args):
    subprocess.run(["openssl", *map(str, args)], check=True, capture_output=True)


def is_pqc_supported() -> bool:
    """The openssl tool, Python and the station need to support ML-DSA"""
    if ssl.OPENSSL_VERSION_INFO < (3, 5):
        return False
    algorithms = subprocess.run(["openssl", "list", "-signature-algorithms"], capture_output=True, text=True).stdout
    return "ML-DSA-65" in algorithms


@dataclass
class PqcPki:
    """PKI with classical and quantum-safe certificates, created with the openssl tool in a directory"""

    directory: Path

    def path(self, name) -> Path:
        return self.directory / f"{name}.pem"

    def create_root(self, name, *key_type):
        key = self.directory / f"{name}.key"
        openssl("req", "-x509", "-newkey", *key_type, "-noenc", "-keyout", key, "-out", self.path(name), "-days", 1,
                "-subj", f"/CN={name}", "-addext", "keyUsage=critical,keyCertSign")  # fmt: skip

    def create_leaf(self, name, root, common_name, usage, *key_type):
        key, csr = self.directory / f"{name}.key", self.directory / f"{name}.csr"
        name_type = "IP" if usage == "serverAuth" else "DNS"
        openssl("req", "-newkey", *key_type, "-noenc", "-keyout", key, "-out", csr, "-subj", f"/CN={common_name}",
                "-addext", f"extendedKeyUsage={usage}",
                "-addext", f"subjectAltName={name_type}:{common_name}")  # fmt: skip
        self.sign(csr, root, self.path(name))

    def sign(self, csr, root, certificate):
        openssl("x509", "-req", "-in", csr, "-CA", self.path(root), "-CAkey", self.directory / f"{root}.key",
                "-days", 365, "-copy_extensions", "copy", "-out", certificate)  # fmt: skip


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.everest_core_config("everest-config-ocpp201.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.skipif(not is_pqc_supported(), reason="needs OpenSSL 3.5")
class TestPqcPolicy:
    @pytest.fixture
    def pki(self, tmp_path) -> PqcPki:
        pki = PqcPki(tmp_path)
        p384 = ("ec", "-pkeyopt", "ec_paramgen_curve:P-384")
        for name, key_type in (("classical", p384), ("pqc", ("ML-DSA-65",))):
            pki.create_root(f"{name}-root", *key_type)
            pki.create_leaf(f"{name}-csms", f"{name}-root", "127.0.0.1", "serverAuth", *key_type)
        station = tmp_path / "station"
        station.mkdir()
        pki.create_leaf("station/CSMS_LEAF", "classical-root", "station", "clientAuth", *p384)
        return pki

    @pytest.fixture
    def everest_config_strategies(self, everest_config_strategies, pki) -> list:
        roots = pki.path("roots")
        roots.write_text("".join(pki.path(f"{name}-root").read_text() for name in ("classical", "pqc")))
        station = str(pki.directory / "station")
        options = {
            "csms_ca_bundle": str(roots),
            "csms_leaf_cert_directory": station,
            "csms_leaf_key_directory": station,
        }
        return [*everest_config_strategies, EvseSecurityOptions(options)]

    @pytest.fixture
    def csms_ssl_context(self, pki, everest_config_strategies) -> ssl.SSLContext:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        for name in ("classical", "pqc"):
            context.load_cert_chain(pki.path(f"{name}-csms"), pki.directory / f"{name}-csms.key")
        context.load_verify_locations(pki.path("roots"))
        context.verify_mode = ssl.CERT_OPTIONAL
        return context

    @pytest.fixture
    def signing_requests(self, central_system) -> asyncio.Queue:
        """CSRs of the station, which exceed the length that the OCPP schema allows"""
        requests = asyncio.Queue()

        @on(Action.sign_certificate, skip_schema_validation=True)
        def on_sign_certificate(**kwargs):
            requests.put_nowait(kwargs["csr"])
            return call_result.SignCertificate(status="Accepted")

        central_system.function_overrides.append(("on_sign_certificate", on_sign_certificate))
        return requests

    @staticmethod
    def client_certificate_size(charge_point) -> int:
        der = charge_point._connection.transport.get_extra_info("ssl_object").getpeercert(binary_form=True)
        return len(der or b"")

    @pytest.mark.ocpp_config_adaptions(SECURITY_PROFILE_2)
    async def test_switch_with_security_profile_2(self, central_system, charge_point):
        assert await set_policy(charge_point, PQC_2026) == "Accepted"
        await wait_for_event(central_system, "SecurityPolicyUpdated", PQC_2026)
        charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=False)
        assert await get_policies(charge_point) == (PQC_2026, PQC_2026)

        assert await set_policy(charge_point, TLS13_2025) == "Accepted"
        await wait_for_event(central_system, "SecurityPolicyUpdated", TLS13_2025)
        charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=False)
        assert await get_policies(charge_point) == (TLS13_2025, TLS13_2025)

    @pytest.mark.ocpp_config_adaptions(SECURITY_PROFILE_3, COUNTRY_NAME)
    async def test_switch_with_security_profile_3(self, signing_requests, central_system, charge_point, pki):
        """The station requests the quantum-safe client certificate before it changes the policy"""
        assert 0 < self.client_certificate_size(charge_point) < 1000
        assert await set_policy(charge_point, PQC_2026) == "Accepted"

        csr = pki.directory / "request.csr"
        csr.write_text(await asyncio.wait_for(signing_requests.get(), 30))
        assert await get_policies(charge_point) == (PQC_2026, TLS12_2020)
        assert policy_events(central_system) == []

        pki.sign(csr, "pqc-root", pki.path("signed"))
        response = await charge_point.call(
            call.CertificateSigned(
                certificate_chain=pki.path("signed").read_text(), certificate_type="ChargingStationCertificate"
            ),
            skip_schema_validation=True,
        )
        assert response.status == "Accepted"

        await wait_for_event(central_system, "SecurityPolicyUpdated", PQC_2026)
        charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=False)
        assert self.client_certificate_size(charge_point) > 5000
        assert await get_policies(charge_point) == (PQC_2026, PQC_2026)

    @pytest.mark.ocpp_config_adaptions(SECURITY_PROFILE_3, COUNTRY_NAME)
    async def test_classical_certificate_is_refused(self, signing_requests, central_system, charge_point, pki):
        assert await set_policy(charge_point, PQC_2026) == "Accepted"
        await asyncio.wait_for(signing_requests.get(), 30)
        response = await charge_point.call(
            call.CertificateSigned(
                certificate_chain=pki.path("station/CSMS_LEAF").read_text(),
                certificate_type="ChargingStationCertificate",
            )
        )
        assert response.status == "Rejected"
        await wait_for_event(central_system, "SecurityPolicyUpdateFailed", PQC_2026)
        assert await get_policies(charge_point) == (TLS12_2020, TLS12_2020)
