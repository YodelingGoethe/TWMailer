#include "ldap_auth.h"
#include <iostream>
#include <ldap.h> //OpenLDAP C-API

using namespace std;

#define error cerr <<

bool ldap_authenticate(const std::string &username, const std::string &password)
{
    if (password.empty())
    {
        return false;
    }
    LDAP *ldap = nullptr;
    if (ldap_initialize(&ldap, "ldap://ldap.technikum-wien.at:389") != LDAP_SUCCESS)
    {
        error "ldap_initialize() failed\n";
        return false;
    }
    const int version = LDAP_VERSION3;
    int rc = ldap_set_option(ldap, LDAP_OPT_PROTOCOL_VERSION, &version);
    if (rc==LDAP_OPT_SUCCESS)
    {
        rc = ldap_start_tls_s(ldap, nullptr, nullptr);
    }
    if (rc == LDAP_SUCCESS)
    {
        const string bind_dn = "uid=" + username + ",ou=people,dc=technikum-wien,dc=at";
        BerValue credentials;
        credentials.bv_val = const_cast<char *>(password.c_str()); //Has to be a char* for the C api
        credentials.bv_len = password.size();
        BerValue *server_credentials = nullptr;
        rc = ldap_sasl_bind_s(ldap, bind_dn.c_str(), LDAP_SASL_SIMPLE, &credentials, nullptr, nullptr, &server_credentials);
        if (server_credentials) ber_bvfree(server_credentials);
    }
    if (rc != LDAP_SUCCESS)
    {
        error "LDAP error: " << ldap_err2string(rc) << "\n";
    }
    ldap_unbind_ext_s(ldap, nullptr, nullptr);
    return rc == LDAP_SUCCESS;
}
