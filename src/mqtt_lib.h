#ifndef MQTT_LIB_H
#define MQTT_LIB_H
#include "interpreter.h"
#include "vm.h"
void mqtt_register_all(Environment *env);
void mqtt_register_all_vm(VM *vm);
#endif
