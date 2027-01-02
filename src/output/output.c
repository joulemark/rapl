#include "output.h"

#include "../util/util.h"

#include <inttypes.h>
#include <string.h>

/* Length of the UTF-8 sequence at text, or 0 if it is not valid. */
static size_t utf8_length(const unsigned char *text) {
    unsigned char lead = text[0];
    size_t length;
    uint32_t value, smallest;
    if (lead < 0x80) {
        return 1;
    }
    if ((lead & 0xe0) == 0xc0) {
        length = 2, value = lead & 0x1f, smallest = 0x80;
    } else if ((lead & 0xf0) == 0xe0) {
        length = 3, value = lead & 0x0f, smallest = 0x800;
    } else if ((lead & 0xf8) == 0xf0) {
        length = 4, value = lead & 0x07, smallest = 0x10000;
    } else {
        return 0;
    }
    for (size_t i = 1; i < length; i++) {
        if ((text[i] & 0xc0) != 0x80) {
            return 0;
        }
        value = (value << 6) | (text[i] & 0x3fu);
    }
    if (value < smallest || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
        return 0;
    }
    return length;
}

bool output_string(FILE *file, const char *text, size_t max_characters) {
    const unsigned char *at = (const unsigned char *)text;
    size_t characters = 0;
    for (size_t length; *at != '\0'; at += length) {
        length = utf8_length(at);
        if (length == 0 || ++characters > max_characters) {
            return false;
        }
    }
    if (characters == 0) {
        return false;
    }
    fputc('"', file);
    for (at = (const unsigned char *)text; *at != '\0'; at++) {
        if (*at == '"' || *at == '\\') {
            fputc('\\', file);
            fputc(*at, file);
        } else if (*at < 0x20 || *at == 0x7f) {
            fprintf(file, "\\u%04x", *at);
        } else {
            fputc(*at, file);
        }
    }
    fputc('"', file);
    return !ferror(file);
}

bool output_write(FILE *file, const struct machine *machine, const struct energy *energy,
                  const struct sensors *sensors, const struct run_result *result, uint64_t order) {
    struct tm time;
    char started[32];
    if (gmtime_r(&result->started.tv_sec, &time) == NULL ||
        strftime(started, sizeof started, "%Y-%m-%dT%H:%M:%S", &time) == 0 || sensors->samples == 0 ||
        result->duration_ns == 0) {
        return false;
    }
    fputs("{\"schema\":\"0.2.0\",\"key\":{\"raplVersion\":\"" RAPL_VERSION "\"},\"machine\":{\"cpuModel\":", file);
    bool ok = output_string(file, machine->cpu_model, 128);
    fputs(",\"microcode\":", file);
    ok = ok && output_string(file, machine->microcode, 32);
    fputs(",\"kernel\":", file);
    ok = ok && output_string(file, machine->kernel, 128);
    fprintf(file, "},\"runs\":[{\"order\":%" PRIu64 ",\"startedAt\":\"%s.%09ldZ\",\"cores\":\"%s\",\"cpus\":[", order,
            started, result->started.tv_nsec, result->single ? "single" : "multi");
    const char *separator = "";
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
        if (CPU_ISSET((size_t)cpu, &result->cpus)) {
            fprintf(file, "%s%d", separator, cpu);
            separator = ",";
        }
    }
    fputs("],\"energyUj\":{", file);
    for (size_t i = 0; i < energy->count; i++) {
        /* Domain names are restricted to [a-z0-9-] when they are read. */
        fprintf(file, "%s\"%s\":%" PRIu64, i == 0 ? "" : ",", energy->domains[i].name, energy->domains[i].total);
    }
    fprintf(file,
            "},\"durationNs\":%" PRIu64 ",\"cpuTimeUs\":%" PRIu64 ",\"cpuUtilization\":%.6f,"
            "\"memoryPeakBytes\":%" PRIu64 ",\"memoryAverageBytes\":%" PRIu64 ",\"cacheMisses\":%" PRIu64
            ",\"temperatureMilliC\":%" PRIu64 ",\"frequencyKHz\":%" PRIu64 "}]}\n",
            result->duration_ns, result->cpu_time_us,
            (double)result->cpu_time_us * 1000.0 / (double)result->duration_ns, result->memory_peak,
            result->memory_average, result->cache_misses, sensors->temperature_sum / sensors->samples,
            sensors->frequency_sum / sensors->samples);
    return ok && !ferror(file);
}
