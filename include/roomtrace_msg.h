/*
 * roomtrace_msg.h - message contract between the sensor processes and the hub.
 *
 * STATUS: PROPOSED by Edgar, awaiting Leen's confirmation.
 * Revision 2: adds "type" and "seq", heartbeat and status messages.
 * Shared file: change only with both partners' agreement.
 *
 * Transport: Unix domain socket, SOCK_DGRAM. The hub creates RT_SOCK_DIR and
 * binds RT_SOCK_PATH; sensors sendto() RT_SOCK_PATH. If the hub is down,
 * sendto() fails (ENOENT/ECONNREFUSED); the sensor drops that message and
 * keeps running. This is the only socket between sensors and hub.
 *
 * Message: one JSON object per datagram, fields in any order, no others.
 * At most RT_MSG_MAX bytes, no trailing newline or NUL. String values contain
 * no backslash escapes.
 *
 * Every message has:
 *   "type"         string, one of RT_TYPE_*
 *   "seq"          integer, 0 <= seq <= RT_SEQ_MAX. Counts every message a
 *                  sensor process sends (all types), starting at 0 when the
 *                  process starts and adding 1 per message. A jump means
 *                  messages were lost; a drop means the sensor restarted.
 *   "sensor"       string, one of RT_SENSOR_*
 *   "timestamp"    string, ISO 8601 UTC with milliseconds,
 *                  "YYYY-MM-DDTHH:MM:SS.mmmZ" (exactly RT_TS_LEN chars)
 *
 * type "reading" also has exactly:
 *   "measurement"  string, one of RT_MEAS_*
 *   "value"        number, never NaN or Inf (skip a failed read instead)
 *   "unit"         string, one of RT_UNIT_*
 *
 * type "heartbeat" has nothing else. Each sensor sends one every
 * RT_HEARTBEAT_PERIOD_MS, even while its reads are failing. A sensor with no
 * message for RT_HEARTBEAT_TIMEOUT_MS is flagged as missing.
 *
 * type "status" also has:
 *   "state"        string, one of RT_STATE_*
 *   "detail"       optional string, at most RT_DETAIL_MAX chars
 * Sent when the sensor's state changes (e.g. a read starts failing).
 *
 * Valid reading combinations and their sample periods:
 *   bme280    temperature  C     every RT_BME280_PERIOD_MS
 *   bme280    humidity     %RH   every RT_BME280_PERIOD_MS
 *   bme280    pressure     hPa   every RT_BME280_PERIOD_MS
 *   veml7700  light        lux   every RT_VEML7700_PERIOD_MS
 * One BME280 sample sends three readings, each with its own seq.
 */
#ifndef ROOMTRACE_MSG_H
#define ROOMTRACE_MSG_H

#define RT_SOCK_DIR  "/tmp/roomtrace"
#define RT_SOCK_PATH RT_SOCK_DIR "/hub.sock"

#define RT_MSG_MAX    256
#define RT_TS_LEN     24
#define RT_DETAIL_MAX 64
#define RT_SEQ_MAX    9007199254740991ULL /* 2^53 - 1: exact in a JSON number */

#define RT_HEARTBEAT_PERIOD_MS  1000
#define RT_HEARTBEAT_TIMEOUT_MS 5000
#define RT_VEML7700_PERIOD_MS   1000
#define RT_BME280_PERIOD_MS     10000

#define RT_TYPE_READING   "reading"
#define RT_TYPE_HEARTBEAT "heartbeat"
#define RT_TYPE_STATUS    "status"

#define RT_SENSOR_BME280   "bme280"
#define RT_SENSOR_VEML7700 "veml7700"

#define RT_MEAS_TEMPERATURE "temperature"
#define RT_MEAS_HUMIDITY    "humidity"
#define RT_MEAS_PRESSURE    "pressure"
#define RT_MEAS_LIGHT       "light"

#define RT_UNIT_C   "C"
#define RT_UNIT_RH  "%RH"
#define RT_UNIT_HPA "hPa"
#define RT_UNIT_LUX "lux"

#define RT_STATE_OK         "ok"          /* sensor working */
#define RT_STATE_READ_ERROR "read_error"  /* a read failed */
#define RT_STATE_NOT_FOUND  "not_found"   /* device does not answer on the bus */
#define RT_STATE_RECOVERED  "recovered"   /* reads work again after an error */

/*
 * Optional sender formats (the hub accepts any field order). seq is
 * unsigned long long. For example:
 *   n = snprintf(buf, RT_MSG_MAX, RT_READING_FMT, seq, sensor, ts,
 *                measurement, value, unit);
 * n < 0 or n >= RT_MSG_MAX means the message is not valid; do not send it.
 * RT_STATUS_FMT always includes "detail"; pass "" when there is none.
 */
#define RT_READING_FMT "{\"type\":\"reading\",\"seq\":%llu,\"sensor\":\"%s\"," \
                       "\"timestamp\":\"%s\",\"measurement\":\"%s\"," \
                       "\"value\":%.2f,\"unit\":\"%s\"}"
#define RT_HEARTBEAT_FMT "{\"type\":\"heartbeat\",\"seq\":%llu,\"sensor\":\"%s\"," \
                         "\"timestamp\":\"%s\"}"
#define RT_STATUS_FMT "{\"type\":\"status\",\"seq\":%llu,\"sensor\":\"%s\"," \
                      "\"timestamp\":\"%s\",\"state\":\"%s\",\"detail\":\"%s\"}"

#endif
