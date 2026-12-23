#pragma once
#define FILE_APPEND 1
struct File { bool ok = true; operator bool() const { return ok; } void println(const char* l) { printf("CSV %s\n", l); } void close() {} };
struct SDStub { bool exists(const char*) { return true; } File open(const char*, int) { return File(); } };
extern SDStub SD;
