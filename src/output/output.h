#ifndef RAPL_OUTPUT_H
#define RAPL_OUTPUT_H

#include "../run/run.h"

#include <stdbool.h>
#include <stdio.h>

/*
 * Write the part of the result document that rapl owns: schema, key.raplVersion, machine and one
 * run. The pipeline adds the remaining fields of schemas/result.schema.json.
 */
bool output_write(FILE *file, const struct machine *machine, const struct energy *energy,
                  const struct sensors *sensors, const struct run_result *result, uint64_t order);

/* A JSON string; false if text is not valid UTF-8 or longer than max_characters. */
bool output_string(FILE *file, const char *text, size_t max_characters);

#endif
