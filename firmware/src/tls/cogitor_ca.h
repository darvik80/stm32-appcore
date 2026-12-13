#ifndef TLS_COGITOR_CA_H
#define TLS_COGITOR_CA_H

/**
 * @file cogitor_ca.h
 * @brief Trust anchor for the Cogitor IoT Platform (MQTTS :8883).
 *
 * EC P-256 self-signed CA "Cogitor IoT CA 2026-12-04" (valid until 2036-12-01),
 * downloaded from https://iot.cogitor.dev/api/v1/mqtt/ca.pem. Public data.
 */

namespace cogitor::tls {

inline constexpr char kCogitorCaPem[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBiDCCAS6gAwIBAgIQQ6e8//PqiEES8hHqh+TOVDAKBggqhkjOPQQDAjAkMSIw\n"
    "IAYDVQQDExlDb2dpdG9yIElvVCBDQSAyMDI2LTEyLTA0MB4XDTI2MTIwNDEwMjIw\n"
    "MVoXDTM2MTIwMTEwMjIwMVowJDEiMCAGA1UEAxMZQ29naXRvciBJb1QgQ0EgMjAy\n"
    "Ni0xMi0wNDBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABCEXDhqY4nIxPnJ7iFY+\n"
    "aYg9b6KYfTj8PHNy6yP2Tv/OtYXZLkU3BFXAiO/8PtHxMHfdxiHrGp8fz083yx37\n"
    "lOajQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNVHRMBAf8EBTADAQH/MB0GA1UdDgQW\n"
    "BBTim7LYigzGuFPxj6dP5wMk7DXQcjAKBggqhkjOPQQDAgNIADBFAiB0L2jCbipF\n"
    "QXdphUs+j0tyVnh6xEZCJ/I03ilyXRfpswIhAMdXWaj575NTjlQx2z5dSDglHe+o\n"
    "gA/xlq7HChW/I3V+\n"
    "-----END CERTIFICATE-----\n";

} // namespace cogitor::tls

#endif // TLS_COGITOR_CA_H
