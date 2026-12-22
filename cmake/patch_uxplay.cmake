# Copies UxPlay's lib/ into the build tree and applies the one source change this app needs
# (docs/security-hardening-design.md 3, audit finding F-2): report_client_request receives the
# address of the connection that sent the SETUP. The receiver used to take the most recent
# "Remote: <ip>" log line instead, which any other TCP peer could overwrite.
#
# Each replacement must match exactly once; when a UxPlay update changes the code around it the
# configure step fails here instead of building an unpatched receiver.

function(_mar_replace_once file old new)
  file(READ "${file}" text)
  string(FIND "${text}" "${old}" first)
  if(first EQUAL -1)
    message(FATAL_ERROR "patch_uxplay: anchor not found in ${file}:\n${old}")
  endif()
  string(LENGTH "${old}" old_len)
  math(EXPR after "${first} + ${old_len}")
  string(SUBSTRING "${text}" ${after} -1 rest)
  string(FIND "${rest}" "${old}" second)
  if(NOT second EQUAL -1)
    message(FATAL_ERROR "patch_uxplay: anchor found more than once in ${file}:\n${old}")
  endif()
  string(REPLACE "${old}" "${new}" text "${text}")
  file(WRITE "${file}" "${text}")
endfunction()

function(mar_patch_uxplay src dst)
  file(REMOVE_RECURSE "${dst}")
  file(COPY "${src}/" DESTINATION "${dst}")

  _mar_replace_once("${dst}/raop.h"
    "void  (*report_client_request) (void *cls, char *deviceid, char *model, char *name, bool *admit);"
    "void  (*report_client_request) (void *cls, char *deviceid, char *model, char *name, const char *remote_ip, bool *admit);")

  _mar_replace_once("${dst}/raop_handlers.h"
    "            raop->callbacks.report_client_request(raop->callbacks.cls, deviceID, model, name, &admit_client);"
    "            char client_ip[64] = { 0 };  /* my-airplay-receiver: address of this connection */
            utils_ipaddress_to_string(conn->remotelen, conn->remote, conn->zone_id, client_ip, (int) sizeof(client_ip));
            raop->callbacks.report_client_request(raop->callbacks.cls, deviceID, model, name, client_ip, &admit_client);")

  message(STATUS "UxPlay lib/ copied to ${dst} with the client-address patch")
endfunction()
