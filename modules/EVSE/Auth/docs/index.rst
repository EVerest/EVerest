.. _everest_modules_handwritten_Auth:

.. ===========
.. Auth Module
.. ===========

This module handles incoming authorization and reservation requests.

The task of the module is to receive tokens from token providers, validate them and assign them to EvseManagers.
It is responsible for providing authorization to EvseManagers and for stopping transactions at the EvseManagers if a token
or parent id token is presented to stop a transaction. In addition, the module is responsible for managing all
reservations and matching them with incoming tokens.

The module contains the logic to select a connector for incoming tokens (e.g. by waiting for a car plug in, user
interface, random selection, etc.). The algorithm is configurable via the ``selection_algorithm`` config key, which
accepts four values; three of them (``FindFirst``, ``PlugEvents`` and ``PlugEventsLIFO``) are implemented. The
available algorithms are described in `Selection Algorithm`_.

The following flow diagram gives a simplified overview of how an incoming token is handled by the module.

.. mermaid::

    flowchart TD
        A[Token received] --> B[Validate the token]
        B --> C{Token valid?}
        C -- no --> RJ[["Rejected"]]
        C -- yes --> W{"deauthorize_on_reswipe<br/>and token shares<br/>its group with a pending<br/>authorization?"}
        W -- yes --> WD[["Withdrawn"]]
        W -- no --> D{"Should the token stop<br/>an ongoing transaction?"}
        D -- yes --> D2{"stop_transaction_on_reswipe?"}
        D2 -- true --> E[Stop the transaction]
        E --> RS[["Transaction stopped"]]
        D2 -- false --> RE[["Publish UsedToReauthorize<br/>(transaction continues)"]]
        D -- no --> F["Select an available connector<br/>using the configured algorithm"]
        F -- "none available or timeout" --> RJ
        F -- selected --> G[Authorize the connector]
        G --> RA[["Authorized"]]

.. note::

    The diagram above is simplified to show the essential flow. It omits some details, such as whether the token was
    already validated by the provider, deauthorizing already validated pending tokens, reservation matching, the
    distinction between master-pass-group and parent-id-token stops, and authorization being withdrawn while waiting
    for a plug in. Note that master-pass-group is not affected by the ``stop_transaction_on_reswipe`` or
    ``deauthorize_on_reswipe`` config options: a master pass token always deauthorizes and/or stops ongoing
    transactions. If ``stop_transaction_on_reswipe`` is false, the ``UsedToReauthorize`` event published via the
    ``token_validation_status`` var can be used e.g. by a display application to let the user decide whether to stop
    the transaction manually.

.. note::
    
    The processing of each authorization request and the respective validation runs in an individual thread. This 
    allows the parallel processing of authorization requests.

    If ``reject_tokens_while_waiting_for_plug_in`` is true, at most one accepted token waits for a plug in per EVSE.
    While an accepted token waits for a plug in, a further valid token that could be assigned to one of the same EVSEs
    is rejected. Tokens are still validated in parallel: of two tokens presented shortly after each other, the one
    that is accepted first waits for the plug in.
    Tokens that reference only other EVSEs, stop a transaction or withdraw an authorization are not affected. This is
    useful for charging stations with multiple EVSEs and a shared authorization interface, to make sure that a token
    is assigned to an EVSE before the next token is accepted. The option only applies to the selection algorithms
    ``PlugEvents`` and ``PlugEventsLIFO``.

Integration in EVerest
======================

This module provides implementations for the `reservation` and the `auth` interfaces.

It requires connections to module(s) implementing the `token_provider`, `token_validator` and `evse_manager` interfaces.

The following diagram shows how it integrates with other EVerest modules. A token provider supplies a token, a
token validator checks it, and the Auth module then authorizes the selected connector at the corresponding EVSE
manager.

.. image:: everest_integration.drawio.svg
   :alt: Integration

The module connections of the evse_manager requirement must be connected in the correct order in the EVerest config
file, i.e. the module representing the EVSE with evse id 1 must listed first, EVSE with evse id 2 second and so on.

Selection Algorithm
===================

The selection algorithm contains the logic to select one connector for an incoming token. The algorithm can be
specified within the module config using the key ``selection_algorithm``. When only a single EVSE/connector is
referenced by the request, that connector is selected immediately regardless of the configured algorithm
(single-EVSE fast path). The selection algorithm only becomes relevant when the Auth module manages authorization
requests for multiple connectors.

Four values are accepted for ``selection_algorithm``:

* FindFirst (default)
* PlugEvents
* PlugEventsLIFO
* UserInput (not yet implemented)

FindFirst
---------

``FindFirst`` is the **default** selection algorithm. It is non-blocking. If a referenced EVSE already has a pending
plug-in (the earliest one, if several referenced EVSEs are plugged in) and that EVSE has no active transaction, it is
selected. Otherwise the first referenced EVSE that is available, in the order the connectors are referenced, is
selected. If no referenced EVSE qualifies, the request is not satisfied; the algorithm returns without waiting or
blocking.

PlugEvents
----------

The following flow chart describes how a connector is selected using the ``PlugEvents`` algorithm.

.. mermaid::

    flowchart TD
        A[Token referencing one or more connectors] --> B{Only one referenced connector?}
        B -- yes --> C["Select it immediately<br/>single-EVSE fast path"]
        B -- no --> D{"A referenced connector already has an EV plugged in?"}
        D -- yes --> E["Select the connector waiting longest<br/>among referenced connectors (first-in, first-out)"]
        D -- no --> F["Wait up to connection_timeout for<br/>an EV to be plugged in"]
        F -- "plug-in occurred" --> G{Authorization withdrawn during the wait?}
        G -- no --> E
        G -- yes --> I[["Interrupted"]]
        F -- "timeout elapsed" --> H[["Reject (TimeOut)"]]

If a referenced EVSE already has an EV plugged in, it is selected. Otherwise ``PlugEvents`` blocks for up to
``connection_timeout`` seconds waiting for an EV to be plugged in, and then selects a referenced EVSE where that
happened. If the wait times out, the request is rejected. If authorization is withdrawn during the wait, the wait is
interrupted.

When more than one referenced EVSE has plugged in, selection is **first-in, first-out** (FIFO): the EVSE whose
plug-in has been pending longest is chosen, *not* the one that plugged in most recently. For example, if connector 1
plugs in, then connector 2 plugs in, and an authorization request referencing both connectors arrives afterwards,
connector 1 is selected because its plug-in occurred first. A plug-in stops being a candidate once it is consumed by
an authorization, times out, or its session ends. If you want the opposite (most recent) behavior, use
``PlugEventsLIFO`` instead.

.. note::

    If a user authorizes first while no EV is plugged in, the module waits for an EV to be plugged in before it
    selects the connector. A plug-in timeout may occur, which will require the user to start authorization again to
    begin a charging session.

PlugEventsLIFO
--------------

``PlugEventsLIFO`` behaves exactly like ``PlugEvents`` — it waits for an EV to be plugged in and is subject to the
same ``connection_timeout``, timeout and withdrawal behavior — but when more than one referenced EVSE has plugged in
it makes the opposite choice: it selects the EVSE that plugged in **most recently** (last-in, first-out) instead of
the earliest. Reusing the earlier example, if connector 1 plugs in, then connector 2 plugs in, and an authorization
request referencing both connectors arrives afterwards, ``PlugEventsLIFO`` selects connector 2 (the most recent
plug-in), whereas ``PlugEvents`` would select connector 1.

UserInput
---------

The ``UserInput`` algorithm is not yet implemented. Configuring it will cause the module to report an error when it
needs to select a connector, so it should not be used.

Selection triggers
------------------

The config key ``selection_triggers`` defines which session events of the EvseManager count as a plug-in for the
algorithms above and for the plug-in timeout (``plug_in_timeout_enabled``). It is a comma separated list of:

* ``EVConnected`` (default): a ``SessionStarted`` event with reason ``EVConnected``, i.e. an EV was connected
  (CP state B).
* ``EVSECableInserted``: an ``EVSECableInserted`` event, i.e. a cable was plugged into the EVSE socket, detected
  through the proximity pilot. This lets a user plug the cable into the socket, then present a token, and only then
  connect the EV. The plug-in ends when the cable is removed (``EVSECableRemoved``), even if no EV was ever connected.
  EvseManagers with a fixed cable or in captive cable mode (``keep_cable_locked``) never send ``EVSECableInserted``.

With ``EVSECableInserted``, the timeouts (``connection_timeout``) follow the order in which cable, EV and token arrive:

.. list-table::
   :header-rows: 1

   * - Sequence
     - Behavior
   * - Cable, EV, token
     - The cable insertion registers the plug-in and starts the plug-in timeout. Connecting the EV does not register
       a second plug-in, but restarts the plug-in timeout. The token selects the EVSE and replaces the plug-in
       timeout by the authorization timeout, which the transaction start stops.
   * - Cable, EV, no token
     - The plug-in timeout expires. The cable has to be removed and inserted again. With ``EVConnected`` set,
       disconnecting and reconnecting the EV counts as a new plug-in as well.
   * - Cable, token, EV
     - The token selects the EVSE through its cable plug-in and replaces the plug-in timeout by the authorization
       timeout, so the full ``connection_timeout`` is available to connect the EV, counted from the token. If it
       expires before the transaction starts, the authorization is withdrawn. Removing the cable withdraws it as well.
   * - Token, no cable, no EV
     - The authorization timeout expires and withdraws the authorization.
   * - Token, cable, EV
     - The cable insertion stops the authorization timeout and starts the plug-in timeout. The transaction start
       stops it. Without plug-in timeout, the authorization timeout counted from the token keeps running. A token
       still waiting for a plug-in (``PlugEvents``, ``PlugEventsLIFO``) is selected by the cable insertion, and its
       authorization timeout starts then. Removing the cable before the transaction starts withdraws the authorization.
   * - Token, cable, no EV
     - The plug-in timeout expires and withdraws the authorization. Without plug-in timeout, the authorization
       timeout does.

The plug-in timeout only runs with ``plug_in_timeout_enabled`` and more than one EVSE.

A cable plug-in stays active until a transaction starts, the plug-in timeout expires without a token or the cable is
removed. If the session ends before that with the cable still inserted, because the authorization was withdrawn or the EV
was disconnected, the plug-in is registered again and a new plug-in timeout starts. The next token then selects the same
EVSE without the cable being reinserted.

Every withdrawal in this table is reported through ``token_validation_status``: ``TimedOut`` when a timeout withdraws
the authorization, ``Withdrawn`` when the removal of the cable does.

With an EVSE socket the cable is always inserted before an EV can be connected. If the ``SessionStarted`` event of
the EV connection still arrives before ``EVSECableInserted``, it registers the plug-in (with ``EVConnected`` set) and the
following ``EVSECableInserted`` is ignored. A cable inserted into an EVSE with an active transaction is ignored as well.

With ``EVSECableInserted`` alone, EVSEs with a fixed cable or in captive cable mode, and an EV connected to a cable that
stayed in the socket after the previous session, never produce a plug-in. Use ``EVConnected,EVSECableInserted`` unless
that is intended.

When cable is inserted into an EVSE without connecting the EV and the ``EVSECableInserted`` is enabled, the reported
CSMS state will still be ``Available``. This might cause an inconsistency if a new reservation request is made,
as it will be rejected with ``Occupied``.

Unknown values are ignored with a warning; if no valid value remains, ``EVConnected`` is used.

Connector State Machine
=======================

The Auth module tracks the lifecycle of each connector with a small state machine. It models how a
connector transitions between being available, occupied by a transaction, unavailable (disabled) and
faulted, so that the module knows which connectors can be authorized at any time. The diagram below
shows the six states and the events that drive the transitions.

.. image:: state_chart.drawio.svg
   :alt: Connector state machine

Plug&Charge Authorization
=========================

Please see the :doc:`Plug&Charge configuration guide </how-to-guides/configure-pnc>`
for further information about the Plug&Charge integration in EVerest.
