#ifndef PHP_CHUNKLIGHT_H
#define PHP_CHUNKLIGHT_H

#ifdef __cplusplus
extern "C" {
#endif
#include "php.h"

#define PHP_CHUNKLIGHT_VERSION "0.1.0"

extern zend_module_entry chunklight_module_entry;
#define phpext_chunklight_ptr &chunklight_module_entry
#ifdef __cplusplus
}
#endif

#endif
