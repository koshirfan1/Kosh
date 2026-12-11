#ifndef KOSH_EXT_LIB_H
#define KOSH_EXT_LIB_H
/*
 * ext_lib — extra builtins: UTF-8 aware string helpers, file-system helpers and
 * binary-safe file I/O.
 *
 *   UTF-8   utf8_len(s) utf8_substring(s, start, count) chars(s) ord(s) chr(n) utf8_valid(s)
 *   FS      list_dir(path) make_dir(path) is_dir(path) file_size(path)
 *           copy_file(src, dst) rename_file(from, to)
 *   Binary  read_bytes(path [, offset, count])  -> array of numbers 0..255
 *           write_bytes(path, array [, append])  -> bool
 *
 * len()/substring() keep counting BYTES (existing programs and the networking
 * packages rely on that); use the utf8_* functions for text.
 */
#include "interpreter.h"

void ext_register_all(Environment *env);

void fn_utf8_len(Value *result, Interpreter *interp, int argc, Value *args);
void fn_utf8_substring(Value *result, Interpreter *interp, int argc, Value *args);
void fn_chars(Value *result, Interpreter *interp, int argc, Value *args);
void fn_ord(Value *result, Interpreter *interp, int argc, Value *args);
void fn_chr(Value *result, Interpreter *interp, int argc, Value *args);
void fn_utf8_valid(Value *result, Interpreter *interp, int argc, Value *args);
void fn_list_dir(Value *result, Interpreter *interp, int argc, Value *args);
void fn_make_dir(Value *result, Interpreter *interp, int argc, Value *args);
void fn_is_dir(Value *result, Interpreter *interp, int argc, Value *args);
void fn_file_size(Value *result, Interpreter *interp, int argc, Value *args);
void fn_copy_file(Value *result, Interpreter *interp, int argc, Value *args);
void fn_rename_file(Value *result, Interpreter *interp, int argc, Value *args);
void fn_read_bytes(Value *result, Interpreter *interp, int argc, Value *args);
void fn_write_bytes(Value *result, Interpreter *interp, int argc, Value *args);

#endif
