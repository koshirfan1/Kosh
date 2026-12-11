#include "vm.h"
#include "kosh_stdlib.h"
#include "json_lib.h"
#include "datetime_lib.h"
#include "requests_lib.h"
#include "webi_lib.h"
#include "sqlite_lib.h"
#include "ext_lib.h"

void vm_register_builtins(VM *vm) {
    // Standard Library
    vm_global_set_native(vm, "len",        fn_len);
    vm_global_set_native(vm, "str",        fn_str);
    vm_global_set_native(vm, "num",        fn_num);
    vm_global_set_native(vm, "type",       fn_type);
    vm_global_set_native(vm, "push",       fn_push);
    vm_global_set_native(vm, "range",      fn_range);
    vm_global_set_native(vm, "keys",       fn_keys);
    vm_global_set_native(vm, "has",        fn_has);
    vm_global_set_native(vm, "abs",        fn_abs);
    vm_global_set_native(vm, "sqrt",       fn_sqrt);
    vm_global_set_native(vm, "floor",      fn_floor);
    vm_global_set_native(vm, "ceil",       fn_ceil);
    vm_global_set_native(vm, "round",      fn_round);
    vm_global_set_native(vm, "pow",        fn_pow);
    vm_global_set_native(vm, "min",        fn_min);
    vm_global_set_native(vm, "max",        fn_max);
    vm_global_set_native(vm, "random",     fn_random);
    vm_global_set_native(vm, "clock",      fn_clock);
    vm_global_set_native(vm, "gc_collect", fn_gc_collect);
    vm_global_set_native(vm, "upper",      fn_upper);
    vm_global_set_native(vm, "lower",      fn_lower);
    vm_global_set_native(vm, "trim",       fn_trim);
    vm_global_set_native(vm, "contains",   fn_contains);
    vm_global_set_native(vm, "substring",  fn_substring);
    vm_global_set_native(vm, "split",      fn_split);
    vm_global_set_native(vm, "str_replace",fn_str_replace);
    vm_global_set_native(vm, "input",      fn_input);
    vm_global_set_native(vm, "read_file",  fn_read_file);
    vm_global_set_native(vm, "write_file", fn_write_file);
    vm_global_set_native(vm, "file_exists",fn_file_exists);
    vm_global_set_native(vm, "exit",       fn_exit);
    vm_global_set_native(vm, "sleep",      fn_sleep);
    vm_global_set_native(vm, "base64_decode_to_file", fn_base64_decode_to_file);
    vm_global_set_native(vm, "remove_file", fn_remove_file);
    vm_global_set_native(vm, "write_file_atomic", fn_write_file_atomic);
    vm_global_set_native(vm, "path_real", fn_path_real);
    vm_global_set_native(vm, "file_lock", fn_file_lock);
    vm_global_set_native(vm, "base64_encode", fn_base64_encode);
    vm_global_set_native(vm, "file_unlock", fn_file_unlock);
    vm_global_set_native(vm, "file_mode", fn_file_mode);
    vm_global_set_native(vm, "_sin", fn_sin_native);
    vm_global_set_native(vm, "_cos", fn_cos_native);
    vm_global_set_native(vm, "_tan", fn_tan_native);
    vm_global_set_native(vm, "_asin", fn_asin_native);
    vm_global_set_native(vm, "_acos", fn_acos_native);
    vm_global_set_native(vm, "_atan", fn_atan_native);
    vm_global_set_native(vm, "_atan2", fn_atan2_native);
}

void json_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "json_encode", fn_json_encode);
    vm_global_set_native(vm, "json_decode", fn_json_decode);
}

void datetime_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "now",         fn_now);
    vm_global_set_native(vm, "utcnow",      fn_utcnow);
    vm_global_set_native(vm, "timestamp",   fn_timestamp);
    vm_global_set_native(vm, "date_format", fn_date_format);
    vm_global_set_native(vm, "date_parse",  fn_date_parse);
    vm_global_set_native(vm, "date_diff",   fn_date_diff);
    vm_global_set_native(vm, "date_add",    fn_date_add);
}

void requests_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "http_get",       fn_http_get);
    vm_global_set_native(vm, "http_post",      fn_http_post);
    vm_global_set_native(vm, "http_post_json", fn_http_post_json);
    vm_global_set_native(vm, "http_put",       fn_http_put);
    vm_global_set_native(vm, "http_delete",    fn_http_delete);
    vm_global_set_native(vm, "http_request",   fn_http_request);
    vm_global_set_native(vm, "http_configure", fn_http_configure);
    vm_global_set_native(vm, "url_encode",     fn_url_encode);
    vm_global_set_native(vm, "url_decode",     fn_url_decode);
    vm_global_set_native(vm, "_curl_ftp",      fn_curl_ftp);
    vm_global_set_native(vm, "_curl_smtp",     fn_curl_smtp);
    vm_global_set_native(vm, "_ssh_exec",      fn_ssh_exec);
    vm_global_set_native(vm, "exec",           fn_exec);
    vm_global_set_native(vm, "http_download",  fn_http_download);
}

void webi_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "http_get_h",      fn_http_get_h);
    vm_global_set_native(vm, "http_post_h",     fn_http_post_h);
    vm_global_set_native(vm, "http_put_h",      fn_http_put_h);
    vm_global_set_native(vm, "http_put_json",   fn_http_put_json);
    vm_global_set_native(vm, "http_patch",      fn_http_patch);
    vm_global_set_native(vm, "http_patch_json", fn_http_patch_json);
    vm_global_set_native(vm, "http_delete_h",   fn_http_delete_h);
    vm_global_set_native(vm, "http_head",       fn_http_head);
    vm_global_set_native(vm, "http_serve",      fn_http_serve);
    vm_global_set_native(vm, "secure_token",    fn_secure_token);
    vm_global_set_native(vm, "env_var",         fn_env_var);
    vm_global_set_native(vm, "_webi_render",     fn_webi_render);
    vm_global_set_native(vm, "_webi_render_raw", fn_webi_render_raw);
    vm_global_set_native(vm, "rate_limit_check",fn_rate_limit_check);
    vm_global_set_native(vm, "dns_reverse",     fn_dns_reverse);
    vm_global_set_native(vm, "dns_resolves_to", fn_dns_resolves_to);
    vm_global_set_native(vm, "_webi_mime_type",        fn_webi_mime_type);
    vm_global_set_native(vm, "_webi_safe_static_path", fn_webi_safe_static_path);
    vm_global_set_native(vm, "_webi_resolve_path",     fn_webi_resolve_path);
    vm_global_set_native(vm, "_webi_script_dir",       fn_webi_script_dir);
}

void ext_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "utf8_len",       fn_utf8_len);
    vm_global_set_native(vm, "utf8_substring", fn_utf8_substring);
    vm_global_set_native(vm, "chars",          fn_chars);
    vm_global_set_native(vm, "ord",            fn_ord);
    vm_global_set_native(vm, "chr",            fn_chr);
    vm_global_set_native(vm, "utf8_valid",     fn_utf8_valid);
    vm_global_set_native(vm, "list_dir",       fn_list_dir);
    vm_global_set_native(vm, "make_dir",       fn_make_dir);
    vm_global_set_native(vm, "is_dir",         fn_is_dir);
    vm_global_set_native(vm, "file_size",      fn_file_size);
    vm_global_set_native(vm, "copy_file",      fn_copy_file);
    vm_global_set_native(vm, "rename_file",    fn_rename_file);
    vm_global_set_native(vm, "read_bytes",     fn_read_bytes);
    vm_global_set_native(vm, "write_bytes",    fn_write_bytes);
}
