/*
 * roomtrace_msg.h - message contract between the sensor processes and the hub.
 *
 * STATUS: PROPOSED by Edgar, awaiting Leen's confirmation.
 * Shared file: change only with both partners' agreement.
 *
 * Transport: Unix domain socket, SOCK_DGRAM. The hub creates RT_SOCK_DIR and
 * binds RT_SOCK_PATH; sensors sendto() RT_SOCK_PATH. If the hub is down,
 * sendto() fails (ENOENT/ECONNREFUSED); the sensor drops that reading and
 * keeps running.
 *
 * Message: one reading per datagram, one JSON object with exactly these five
 * fields, in any order:
 *   "sensor"       string, one of RT_SENSOR_*
 *   "measurement"  string, one of RT_MEAS_*
 *   "timestamp"    string, ISO 8601 UTC with milliseconds,
 *                  "YYYY-MM-DDTHH:MM:SS.mmmZ" (exactly RT_TS_LEN chars)
 *   "value"        number, never NaN or Inf (skip a failed read instead)
 *   "unit"         string, one of RT_UNIT_*
 * At most RT_MSG_MAX bytes, no trailing newline or NUL. String values contain
 * no backslash escapes.
 *
 * Valid combinations:
 *   bme280    temperature  C
 *   bme280    humidity     %RH
 *   bme280    pressure     hPa
 *   veml7700  light        lux
 */
#ifndef ROOMTRACE_MSG_H
#define ROOMTRACE_MSG_H

#define RT_SOCK_DIR  "/tmp/roomtrace"
#define RT_SOCK_PATH RT_SOCK_DIR "/hub.sock"

#define RT_MSG_MAX 256
#define RT_TS_LEN  24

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

/*
 * Optional sender format (the hub accepts any field order):
 *   n = snprintf(buf, RT_MSG_MAX, RT_MSG_FMT, sensor, measurement, ts, value, unit);
 * n < 0 or n >= RT_MSG_MAX means the message is not valid; do not send it.
 */
#define RT_MSG_FMT "{\"sensor\":\"%s\",\"measurement\":\"%s\"," \
                   "\"timestamp\":\"%s\",\"value\":%.2f,\"unit\":\"%s\"}"

#endif
