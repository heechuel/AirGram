/*
 * Replacement for third_party/uxplay/lib/dnssd.c.
 *
 * UxPlay's dnssd.c talks to Apple's mDNSResponder (dnssd.dll / Bonjour SDK). This app advertises
 * through its own discovery module instead, so this file implements the
 * same dnssd.h API as plain state: name, hardware address, feature bits, pk and the TXT bytes
 * that the protocol layer echoes back in /info. Nothing here touches the network.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dnssd.h"
#include "dnssd_shim.h"

struct dnssd_s {
  char* name;
  int name_len;
  char* hw_addr;
  int hw_addr_len;
  char* pk; /* owned by raop (raop->pk_str) */
  uint32_t features1;
  uint32_t features2;
  unsigned char pin_pw;
  char* airplay_txt;
  int airplay_txt_len;
  char* raop_txt;
  int raop_txt_len;
};

static char* dup_bytes(const char* src, int len) {
  char* p = (char*)malloc((size_t)len + 1);
  if (p) {
    memcpy(p, src, (size_t)len);
    p[len] = '\0';
  }
  return p;
}

dnssd_t* dnssd_init(const char* name, int name_len, const char* hw_addr, int hw_addr_len, int* error,
                    unsigned char pin_pw) {
  if (error) *error = DNSSD_ERROR_NOERROR;
  if (hw_addr_len > 6) {
    if (error) *error = DNSSD_ERROR_HWADDRLEN;
    return NULL;
  }
  dnssd_t* d = (dnssd_t*)calloc(1, sizeof(dnssd_t));
  if (!d) {
    if (error) *error = DNSSD_ERROR_OUTOFMEM;
    return NULL;
  }
  d->name = dup_bytes(name, name_len);
  d->name_len = name_len;
  d->hw_addr = dup_bytes(hw_addr, hw_addr_len);
  d->hw_addr_len = hw_addr_len;
  d->pin_pw = pin_pw;
  d->features1 = MAR_DNSSD_DEFAULT_FEATURES_1;
  d->features2 = MAR_DNSSD_DEFAULT_FEATURES_2;
  if (!d->name || !d->hw_addr) {
    dnssd_destroy(d);
    if (error) *error = DNSSD_ERROR_OUTOFMEM;
    return NULL;
  }
  return d;
}

/* Advertising is done by the app's discovery module. */
int dnssd_register_raop(dnssd_t* dnssd, unsigned short port) {
  (void)dnssd;
  (void)port;
  return 0;
}
int dnssd_register_airplay(dnssd_t* dnssd, unsigned short port) {
  (void)dnssd;
  (void)port;
  return 0;
}
void dnssd_unregister_raop(dnssd_t* dnssd) { (void)dnssd; }
void dnssd_unregister_airplay(dnssd_t* dnssd) { (void)dnssd; }

const char* dnssd_get_raop_txt(dnssd_t* dnssd, int* length) {
  *length = dnssd->raop_txt_len;
  return dnssd->raop_txt;
}

const char* dnssd_get_airplay_txt(dnssd_t* dnssd, int* length) {
  *length = dnssd->airplay_txt_len;
  return dnssd->airplay_txt;
}

const char* dnssd_get_name(dnssd_t* dnssd, int* length) {
  *length = dnssd->name_len;
  return dnssd->name;
}

const char* dnssd_get_hw_addr(dnssd_t* dnssd, int* length) {
  *length = dnssd->hw_addr_len;
  return dnssd->hw_addr;
}

void dnssd_set_airplay_features(dnssd_t* dnssd, int bit, int val) {
  if (bit < 0 || bit > 63 || val < 0 || val > 1) return;
  uint32_t* f = bit >= 32 ? &dnssd->features2 : &dnssd->features1;
  uint32_t mask = 1u << (bit >= 32 ? bit - 32 : bit);
  if (val) *f |= mask;
  else *f &= ~mask;
}

uint64_t dnssd_get_airplay_features(dnssd_t* dnssd) {
  return ((uint64_t)dnssd->features2 << 32) | dnssd->features1;
}

void dnssd_set_pk(dnssd_t* dnssd, char* pk_str) { dnssd->pk = pk_str; }

void dnssd_destroy(dnssd_t* dnssd) {
  if (!dnssd) return;
  free(dnssd->name);
  free(dnssd->hw_addr);
  free(dnssd->airplay_txt);
  free(dnssd->raop_txt);
  free(dnssd);
}

const char* mar_dnssd_get_pk(dnssd_t* dnssd) { return dnssd->pk; }

int mar_dnssd_set_txt(dnssd_t* dnssd, const char* airplay, int airplay_len, const char* raop,
                      int raop_len) {
  char* a = dup_bytes(airplay, airplay_len);
  char* r = dup_bytes(raop, raop_len);
  if (!a || !r) {
    free(a);
    free(r);
    return -1;
  }
  free(dnssd->airplay_txt);
  free(dnssd->raop_txt);
  dnssd->airplay_txt = a;
  dnssd->airplay_txt_len = airplay_len;
  dnssd->raop_txt = r;
  dnssd->raop_txt_len = raop_len;
  return 0;
}
