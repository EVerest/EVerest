# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Abstract values of the golden vectors (*.hex), in pycrate value notation."""

U = bytes.fromhex
ID = {
    'ChargingInterfaceExtension': U('3EAE3DCBE9554A1D84C6B4EEF86460F3'),
    'ElectricalChargingSystemExtension': U('25992AFF1A58455FAFFDE58EB6F32600'),
    'IPv6SocketExtension': U('A2398E1B3C79495D9CE1BD108DEC564E'),
    'TLS12InfoExtension': U('7C704049C4DD4353967EDAF21C9D453A'),
    'ChargingServiceExtension': U('FAE82704EEBA4892ABCCFE8093B86312'),
    'EMSPInfoExtension': U('AFF57F501E6E4868910C4D76BF35296B'),
    'ACChargingParametersExtension': U('F7F4265C3844447C8D7FBB3857A9B6AB'),
    'ConductiveChargingInterfaceLimitationsExtension': U('27D71E41EA8C4FB2BA431E1E7E60E360'),
    'EVCharacteristicsExtension': U('5FD6334458DC4173B92608F63117D411'),
    'EVSECharacteristicsExtension': U('F0E77C3ADC41477398C9F177F44775BB'),
    # ENP
    'EVSEGridInformationExtension': U('F0E77C3ADC41477398C9F177F44775BB'),
    'GridCodeImpactLevelExtension': U('1034B91D0CF149AEA59BFE3ED3207467'),
    'EVStopReason': U('0815511C2BAC436AAE024B884BFE09C3'),
    'EVSEStopReason': U('BF166E29AA7A4392885292C3AAFF2413'),
    'EVDeratingReason': U('63FDD87D81F74578B7333D7BF64175CE'),
    'EVSEDeratingReason': U('F854EAFF57F94AE79FB4FDAB11B62DAF'),
}


def esdp(*exts):
    return {'esdpExtensionsList': [{'extensionID': ID[t], 'extensionValue': (t, v)} for t, v in exts]}


def enp(*exts):
    return {'enpExtensionsList': [{'extensionID': ID[t], 'extensionValue': (t, v)} for t, v in exts]}


VECTORS = {
    'enp_ev_stop_reason': ('ENPExtensions', enp(('EVStopReason', 'reachedTargetSOC'))),
    'enp_grid': ('ENPExtensions', enp(
        ('EVSEGridInformationExtension', {'gridConnectionPointStatus': 'disconnected',
                                          'localGridOperationMode': 'abnormal'}),
        ('GridCodeImpactLevelExtension', {'gridCodeImpactLevel': 'level2',
                                          'gridCodeImpactLevel2Reason': 'l2UnintentionalIslandProtection'}))),
    'esdp_res_secc': ('ESDPExtensions', esdp(
        ('ChargingInterfaceExtension', {'chargingInterface': 'iec-62196-3-ff', 'interfaceType': 'connector-plug'}),
        ('ElectricalChargingSystemExtension', {'electricalChargingSystemsList': ['iec61851-23-ed2'],
                                               'controlPilotBCBToggleSupport': ['slacValidation']}),
        ('IPv6SocketExtension', {'ipv6SocketTuplesList': [
            {'ipv6Address': U('FE800000000000000000000000000001'), 'tcpPort': 15118,
             'securityProfileList': ['iso-15118-20-2022']}]}),
        ('ChargingServiceExtension', {'chargingServiceTuplesList': [
            {'hlcProtocol': 'iso-15118-20-2022',
             'pricingInformation': {'pricingTypesList': ['absolutePricing']},
             'securityProfileTupleList': [
                 {'securityProfile': 'iso-15118-20-2022', 'authorizationMethodList': ['eim', 'pnc-20'],
                  'energyTransferModeTupleList': [
                      {'energyTransferMode': 'dc', 'controlMode': 'ev-spontaneous'},
                      {'energyTransferMode': 'dc-bpt', 'controlMode': 'evse-controlled'}]}]}]}),
        ('EVSECharacteristicsExtension', {'evseID': 'DE*PNX*E1234*1', 'firmwareVersion': '25.10'}))),
    'esdp_req_evcc': ('ESDPExtensions', esdp(
        ('ChargingInterfaceExtension', {'chargingInterface': 'iec-62196-3-ff', 'interfaceType': 'socket-inlet'}),
        ('ElectricalChargingSystemExtension', {'electricalChargingSystemsList': ['iec61851-23-ed1',
                                                                                 'iec61851-23-ed2']}),
        ('TLS12InfoExtension', {'caRootKeyIdentifiersList': [b'\x11' * 20, b'\x22' * 20]}),
        ('ChargingServiceExtension', {'chargingServiceTuplesList': [
            {'hlcProtocol': 'din-spec-70121-2014', 'securityProfileTupleList': [
                {'securityProfile': 'tcpOnly', 'authorizationMethodList': ['eim'],
                 'energyTransferModeTupleList': [{'energyTransferMode': 'dc', 'controlMode': 'evse-controlled'}]}]},
            {'hlcProtocol': 'iso-15118-2-2014', 'securityProfileTupleList': [
                {'securityProfile': 'iso-15118-2-2014', 'authorizationMethodList': ['eim', 'pnc-2'],
                 'energyTransferModeTupleList': [{'energyTransferMode': 'dc', 'controlMode': 'ev-planned'}]}]}]}),
        ('EMSPInfoExtension', {'emspIdentifiersTuplesList': [
            {'emspIdentifiersList': ['DE-PNX', 'DE-ABC'], 'authorizationMethodsList': ['pnc-2']}]}),
        ('ConductiveChargingInterfaceLimitationsExtension', {'maximumContactorCelsiusTemperature': 90}),
        ('EVCharacteristicsExtension', {'worldManufacturerIdentifier': 'WVW', 'evccSoftwareVersion': '1.2.3'}))),
    'esdp_long_open_type': ('ESDPExtensions', esdp(
        ('EMSPInfoExtension', {'emspIdentifiersTuplesList': [
            {'emspIdentifiersList': [f'DE-EMSP-{i:02d}' for i in range(1, 13)],
             'authorizationMethodsList': ['eim', 'pnc-2']}]}),
        ('ACChargingParametersExtension', {'nominalVoltageList': [230, 120], 'gridFrequencyList': [50],
                                           'numberOfPhases': 3}))),
}


def load_hex(path):
    out = bytearray()
    with open(path) as f:
        for line in f:
            out += bytes.fromhex(line.split('#', 1)[0].replace(' ', '').strip())
    return bytes(out)
