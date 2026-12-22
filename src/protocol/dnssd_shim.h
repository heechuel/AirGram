/* Extensions of the dnssd.h API implemented by dnssd_shim.c. */
#ifndef MAR_DNSSD_SHIM_H
#define MAR_DNSSD_SHIM_H

#include "dnssd.h"

/* Same starting feature set as UxPlay's dnssdint.h (FEATURES_1 / FEATURES_2). */
#define MAR_DNSSD_DEFAULT_FEATURES_1 0x5A7FFEE6u
#define MAR_DNSSD_DEFAULT_FEATURES_2 0x0u

#ifdef __cplusplus
extern "C" {
#endif

/* Hex public key set by raop_set_dnssd(); NULL before that. */
const char* mar_dnssd_get_pk(dnssd_t* dnssd);

/* Stores the encoded TXT records (length-prefixed "key=value" entries) returned by /info. */
int mar_dnssd_set_txt(dnssd_t* dnssd, const char* airplay, int airplay_len, const char* raop,
                      int raop_len);

#ifdef __cplusplus
}
#endif

#endif
