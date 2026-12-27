#pragma once
#include <ArduinoJson.h>

// json_size - every program of the daemon holds JSON strings of any length (lane E2-HST1). ArduinoJson's own default drops
// one of 65,536 characters or more without a word: a spoken reply that was paid for never arrived. The size is part of
// the library's layout, so all files are built with the same one (nimbusd/Makefile, which the Dockerfile uses too).
static_assert(ARDUINOJSON_STRING_LENGTH_SIZE == 4, "build with -DARDUINOJSON_STRING_LENGTH_SIZE=4 (nimbusd/Makefile)");
