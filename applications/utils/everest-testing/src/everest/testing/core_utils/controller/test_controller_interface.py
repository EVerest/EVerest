# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

class TestController():

    """This abstract class defines methods that are used within the test cases
    and should be implemented by you for your specific chargepoint and test
    environment. It includes definitions for the simulated behavior and events of a
    chargepoint and an electric vehicle.
    """

    def start(self):
        """
        This method starts the chargepoint. This includes
        the connection of the OCPP client to the CSMS.
        """
        raise NotImplementedError()

    def stop(self):
        """
        This method stops the chargepoint (similiar to power off). This includes
        the disconnection of the OCPP client from the CSMS.
        """
        raise NotImplementedError()

    def plug_in_default_car(self, connector_id=1):
        """Plug in the configured car with its full protocol, service, and payment preferences."""
        raise NotImplementedError()

    def plug_in(self, connector_id):
        """
        Plug in of an electric vehicle to the chargepoint.
        """
        raise NotImplementedError()

    def plug_in_ac_iso(self, connector_id=1, payment_type="", iso15118_20=False):
        """
        Plug in for AC using ISO 15118-2, or ISO 15118-20 with iso15118_20=True.
        An empty or unknown payment option raises ValueError.
        """
        raise NotImplementedError()

    def plug_in_dc_iso(self, connector_id=1, payment_type="", energy_mode="DC", iso15118_20=False):
        """
        Plug in for DC with the requested payment option.
        energy_mode accepts DC or DC_BPT (case-insensitive). DC defaults to
        ISO 15118-2. DC_BPT or iso15118_20=True requests ISO 15118-20.
        An empty or unknown payment option raises ValueError.
        """
        raise NotImplementedError()

    def plug_out_iso(self, connector_id):
        """
        Plug out of an electric vehicle properly ending the ISO15118 session.
        """
        raise NotImplementedError()
    
    def pause_session(self, connector_id):
        """
        Pause an ongoing charging session.
        """
        raise NotImplementedError()

    def resume_session(self, connector_id):
        """
        Resume a paused charging session.
        """
        raise NotImplementedError()

    def pause_iso_session(self, connector_id):
        """
        Pause an ongoing ISO15118 session initiated by the EV.
        """
        raise NotImplementedError()

    def resume_iso_session_ac(self, connector_id):
        """
        Resume a paused ISO15118 session initiated by the EV.
        """
        raise NotImplementedError()

    def resume_iso_session_dc(self, connector_id):
        """
        Resume a paused ISO15118 session initiated by the EV.
        """
        raise NotImplementedError()

    def plug_out(self, connector_id=1, abrupt=False):
        """
        Unplug after ending an active session cleanly. Use abrupt=True to pull the plug mid-session.
        """
        raise NotImplementedError()

    def swipe(self, token):
        """
        Swipe the given RFID card at the RFID reader of the chargepoint.
        """


    def connect_websocket(self):
        """
        Connect the OCPP client. This method is only used after a disconnect_websocket call
        in the tests.
        """
        raise NotImplementedError()

    def disconnect_websocket(self):
        """
        Disconnects the OCPP client from the CSMS. The chargepoint still is powered up.
        """
        raise NotImplementedError()

    def didoe_fail(self):
        """
        Produces an RCD Error.
        """
        raise NotImplementedError()

    def raise_error(self, error_string, connector_id):
        """
        Produces an error (default MREC6UnderVoltage).
        """
        raise NotImplementedError()

    def clear_error(self, error_string, connector_id):
        """
        Clears an error (default MREC6UnderVoltage).
        """
        raise NotImplementedError()
