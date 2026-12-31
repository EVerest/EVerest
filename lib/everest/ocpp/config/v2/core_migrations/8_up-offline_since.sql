-- Time since the charging station is offline, kept across restarts, so that charging profiles with
-- maxOfflineDuration also expire when the station restarts while offline (OCPP 2.1 K01.FR.101)
CREATE TABLE IF NOT EXISTS OFFLINE_SINCE (
    ID INT PRIMARY KEY NOT NULL,
    TIMESTAMP INT64
);
