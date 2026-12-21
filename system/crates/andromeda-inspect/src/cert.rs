//! Certificate files for the shell's certificate sheet: PEM, DER and PKCS#12, summarised without key material.

use crate::Fail;
use p12_keystore::Pkcs12Archive;
use p12_keystore::error::Error as P12Error;
use serde::Serialize;
use x509_parser::asn1_rs::{Any, FromDer, Oid, Utf8String, oid};
use x509_parser::certificate::X509Certificate;
use x509_parser::extensions::GeneralName;
use x509_parser::parse_x509_certificate;
use x509_parser::pem::Pem;

pub const MAX_INPUT_BYTES: usize = 8 << 20;
const UPN: Oid<'static> = oid!(1.3.6.1.4.1.311.20.2.3);

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Format {
    Pkcs12,
    Pem,
    Der,
}

// The JSON contract with the shell has four flags.
#[allow(clippy::struct_excessive_bools)]
#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Info {
    pub format: Format,
    pub subject_cn: Option<String>,
    pub email: Option<String>,
    pub issuer_cn: Option<String>,
    pub not_after: Option<String>,
    pub dns_names: Vec<String>,
    pub has_key: bool,
    pub needs_password: bool,
    pub wrong_password: bool,
    pub is_ca: bool,
    pub self_signed: bool,
}

impl Info {
    fn locked(format: Format, has_key: bool, needs_password: bool, wrong_password: bool) -> Self {
        Info {
            format,
            subject_cn: None,
            email: None,
            issuer_cn: None,
            not_after: None,
            dns_names: Vec::new(),
            has_key,
            needs_password,
            wrong_password,
            is_ca: false,
            self_signed: false,
        }
    }

    fn of(format: Format, cert: &X509Certificate<'_>, has_key: bool) -> Self {
        let subject = cert.subject();
        let validity = cert.validity().not_after.to_datetime();
        Info {
            format,
            subject_cn: subject.iter_common_name().next().and_then(|cn| cn.as_str().ok()).map(str::to_owned),
            email: email_of(cert),
            issuer_cn: cert.issuer().iter_common_name().next().and_then(|cn| cn.as_str().ok()).map(str::to_owned),
            not_after: Some(format!("{:04}-{:02}-{:02}", validity.year(), u8::from(validity.month()), validity.day())),
            dns_names: dns_names_of(cert),
            has_key,
            needs_password: false,
            wrong_password: false,
            is_ca: cert.basic_constraints().ok().flatten().is_some_and(|bc| bc.value.ca),
            self_signed: subject.as_raw() == cert.issuer().as_raw(),
        }
    }
}

pub fn inspect(data: &[u8], password: Option<&str>) -> Result<Info, Fail> {
    if contains(data, b"-----BEGIN ") {
        return inspect_pem(data, password.is_some());
    }
    if let Ok((_, cert)) = parse_x509_certificate(data) {
        return Ok(Info::of(Format::Der, &cert, false));
    }
    inspect_pkcs12(data, password)
}

fn contains(haystack: &[u8], needle: &[u8]) -> bool {
    haystack.windows(needle.len()).any(|w| w == needle)
}

fn inspect_pem(data: &[u8], has_password: bool) -> Result<Info, Fail> {
    let mut certs = Vec::new();
    let mut has_key = false;
    let mut key_encrypted = false;
    for block in Pem::iter_from_buffer(data) {
        let Ok(block) = block else { continue };
        if block.label.ends_with("PRIVATE KEY") {
            has_key = true;
            key_encrypted |= block.label == "ENCRYPTED PRIVATE KEY";
        } else if block.label == "CERTIFICATE"
            || block.label == "X509 CERTIFICATE"
            || block.label == "TRUSTED CERTIFICATE"
        {
            certs.push(block.contents);
        }
    }
    key_encrypted |= contains(data, b"Proc-Type: 4,ENCRYPTED");
    let candidates: Vec<Candidate<'_>> = certs
        .iter()
        .filter_map(|der| parse_x509_certificate(der).ok().map(|(_, cert)| Candidate { cert, local_id: None }))
        .collect();
    let leaf = pick_leaf(&candidates, &[]).ok_or_else(Fail::not_found)?;
    let mut info = Info::of(Format::Pem, leaf, has_key);
    info.needs_password = has_key && key_encrypted && !has_password;
    Ok(info)
}

fn inspect_pkcs12(data: &[u8], password: Option<&str>) -> Result<Info, Fail> {
    let archive = match Pkcs12Archive::from_pkcs12(data, password.unwrap_or("")) {
        Ok(archive) => archive,
        Err(P12Error::MacError(_) | P12Error::UnpadError | P12Error::Pkcs5Error(_)) => {
            return Ok(Info::locked(Format::Pkcs12, false, password.is_none(), password.is_some()));
        }
        Err(P12Error::UnsupportedEncryptionScheme | P12Error::UnsupportedMacAlgorithm) => {
            return Err(Fail::error("unsupported-encryption"));
        }
        Err(_) => return Err(Fail::not_found()),
    };
    let candidates: Vec<Candidate<'_>> = archive
        .certs
        .iter()
        .filter_map(|bag| {
            let (_, cert) = parse_x509_certificate(bag.cert.as_der()).ok()?;
            Some(Candidate { cert, local_id: bag.local_key_id.as_deref() })
        })
        .collect();
    let key_ids: Vec<&[u8]> =
        archive.keys.iter().filter_map(|k| k.local_key_id.as_ref().map(|id| id.0.as_slice())).collect();
    let leaf = pick_leaf(&candidates, &key_ids).ok_or_else(Fail::not_found)?;
    Ok(Info::of(Format::Pkcs12, leaf, !archive.keys.is_empty()))
}

struct Candidate<'a> {
    cert: X509Certificate<'a>,
    local_id: Option<&'a [u8]>,
}

// The certificate that matches a private key, else the one that is no other certificate's issuer, else the first.
fn pick_leaf<'c, 'a>(candidates: &'c [Candidate<'a>], key_ids: &[&[u8]]) -> Option<&'c X509Certificate<'a>> {
    if let Some(found) = candidates.iter().find(|c| c.local_id.is_some_and(|id| key_ids.contains(&id))) {
        return Some(&found.cert);
    }
    candidates
        .iter()
        .enumerate()
        .find(|(i, c)| {
            !candidates
                .iter()
                .enumerate()
                .any(|(j, other)| j != *i && other.cert.issuer().as_raw() == c.cert.subject().as_raw())
        })
        .map(|(_, c)| &c.cert)
        .or_else(|| candidates.first().map(|c| &c.cert))
}

fn email_of(cert: &X509Certificate<'_>) -> Option<String> {
    let mut upn = None;
    if let Ok(Some(san)) = cert.subject_alternative_name() {
        for name in &san.value.general_names {
            match name {
                GeneralName::RFC822Name(mail) => return Some((*mail).to_owned()),
                GeneralName::OtherName(oid, value) if *oid == UPN && upn.is_none() => upn = upn_value(value),
                _ => {}
            }
        }
    }
    upn.or_else(|| cert.subject().iter_email().next().and_then(|mail| mail.as_str().ok()).map(str::to_owned))
}

fn dns_names_of(cert: &X509Certificate<'_>) -> Vec<String> {
    let Ok(Some(san)) = cert.subject_alternative_name() else { return Vec::new() };
    san.value
        .general_names
        .iter()
        .filter_map(|name| match name {
            GeneralName::DNSName(dns) => Some((*dns).to_owned()),
            _ => None,
        })
        .collect()
}

fn upn_value(value: &[u8]) -> Option<String> {
    let (_, explicit) = Any::from_der(value).ok()?;
    let (_, text) = Utf8String::from_der(explicit.data).ok()?;
    Some(text.string())
}

#[cfg(test)]
mod tests {
    use super::*;

    const PASS: &str = "campus-pass";

    fn fixture(name: &str) -> Vec<u8> {
        std::fs::read(format!("{}/tests/fixtures/{name}", env!("CARGO_MANIFEST_DIR"))).unwrap()
    }

    fn ada(format: Format, has_key: bool) -> Info {
        Info {
            format,
            subject_cn: Some("Ada Lovelace".into()),
            email: Some("ada@san.example".into()),
            issuer_cn: Some("Ada Lovelace".into()),
            not_after: Some(String::new()),
            dns_names: Vec::new(),
            has_key,
            needs_password: false,
            wrong_password: false,
            is_ca: false,
            self_signed: true,
        }
    }

    fn without_date(mut info: Info) -> Info {
        assert!(info.not_after.as_deref().is_some_and(|d| d.len() == 10 && d.as_bytes()[4] == b'-'));
        info.not_after = Some(String::new());
        info
    }

    #[test]
    fn pem_certificate() {
        let info = inspect(&fixture("cert.pem"), None).unwrap();
        assert!(info.not_after.as_deref().unwrap().starts_with("2126-"));
        assert_eq!(without_date(info), ada(Format::Pem, false));
    }

    #[test]
    fn der_certificate() {
        assert_eq!(without_date(inspect(&fixture("cert.der"), None).unwrap()), ada(Format::Der, false));
    }

    #[test]
    fn pem_certificate_and_key() {
        assert_eq!(without_date(inspect(&fixture("cert-key.pem"), None).unwrap()), ada(Format::Pem, true));
    }

    #[test]
    fn modern_pkcs12() {
        assert_eq!(without_date(inspect(&fixture("modern.p12"), Some(PASS)).unwrap()), ada(Format::Pkcs12, true));
    }

    #[test]
    fn legacy_pkcs12() {
        assert_eq!(without_date(inspect(&fixture("legacy.p12"), Some(PASS)).unwrap()), ada(Format::Pkcs12, true));
    }

    #[test]
    fn pkcs12_without_password_needs_one() {
        for name in ["modern.p12", "legacy.p12"] {
            let info = inspect(&fixture(name), None).unwrap();
            assert_eq!(info, Info::locked(Format::Pkcs12, false, true, false), "{name}");
        }
    }

    #[test]
    fn pkcs12_wrong_password() {
        for name in ["modern.p12", "legacy.p12"] {
            let info = inspect(&fixture(name), Some("nope")).unwrap();
            assert_eq!(info, Info::locked(Format::Pkcs12, false, false, true), "{name}");
        }
    }

    #[test]
    fn pkcs12_leaf_is_chosen_over_the_ca() {
        let info = inspect(&fixture("chain.p12"), Some(PASS)).unwrap();
        assert_eq!(info.subject_cn.as_deref(), Some("Grace Hopper"));
        assert_eq!(info.issuer_cn.as_deref(), Some("Grace Hopper"));
        assert_eq!(info.email.as_deref(), Some("grace@upn.example"));
        assert!(info.has_key && !info.is_ca);
    }

    #[test]
    fn upn_is_the_email_when_there_is_no_rfc822_name() {
        let info = inspect(&fixture("upn.pem"), None).unwrap();
        assert_eq!(info.email.as_deref(), Some("grace@upn.example"));
    }

    #[test]
    fn ca_certificate() {
        let info = inspect(&fixture("ca.pem"), None).unwrap();
        assert!(info.is_ca);
        assert!(info.self_signed);
        assert!(info.dns_names.is_empty());
        assert_eq!(info.subject_cn.as_deref(), Some("Campus Root CA"));
        assert_eq!(info.email, None);
    }

    #[test]
    fn ca_signed_leaf_is_not_self_signed_and_keeps_dns_names() {
        const LEAF_DER: &[u8] = &[
            0x30, 0x82, 0x01, 0x73, 0x30, 0x82, 0x01, 0x19, 0xa0, 0x03, 0x02, 0x01, 0x02, 0x02, 0x14, 0x3e, 0x16, 0xa3,
            0x91, 0xa3, 0x27, 0x80, 0x95, 0x49, 0xb3, 0xa9, 0x5a, 0xb1, 0x68, 0xe1, 0x5c, 0x93, 0x36, 0x1c, 0x6b, 0x30,
            0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02, 0x30, 0x12, 0x31, 0x10, 0x30, 0x0e, 0x06,
            0x03, 0x55, 0x04, 0x03, 0x0c, 0x07, 0x54, 0x65, 0x73, 0x74, 0x20, 0x43, 0x41, 0x30, 0x20, 0x17, 0x0d, 0x32,
            0x36, 0x31, 0x32, 0x32, 0x31, 0x30, 0x32, 0x30, 0x38, 0x30, 0x39, 0x5a, 0x18, 0x0f, 0x32, 0x31, 0x32, 0x36,
            0x31, 0x31, 0x32, 0x37, 0x30, 0x32, 0x30, 0x38, 0x30, 0x39, 0x5a, 0x30, 0x1d, 0x31, 0x1b, 0x30, 0x19, 0x06,
            0x03, 0x55, 0x04, 0x03, 0x0c, 0x12, 0x72, 0x61, 0x64, 0x69, 0x75, 0x73, 0x2e, 0x65, 0x78, 0x61, 0x6d, 0x70,
            0x6c, 0x65, 0x2e, 0x65, 0x64, 0x75, 0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02,
            0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04, 0x0c, 0xdf, 0xb5,
            0xa1, 0xcd, 0xd3, 0x0c, 0x0e, 0x20, 0xa0, 0xb0, 0x25, 0x97, 0x49, 0xd6, 0x42, 0x51, 0x73, 0x46, 0xda, 0xc4,
            0xbf, 0xe4, 0xea, 0xd2, 0x55, 0x9a, 0x32, 0x92, 0xac, 0x01, 0x52, 0x68, 0x20, 0x47, 0xb4, 0x5f, 0xe2, 0x82,
            0x4d, 0x9f, 0xcc, 0x1c, 0x64, 0x03, 0x3e, 0xce, 0x6e, 0x93, 0x67, 0xf5, 0x2d, 0xfa, 0x62, 0xff, 0x0a, 0x83,
            0x31, 0x47, 0x62, 0xb1, 0x69, 0x10, 0xb5, 0xa3, 0x40, 0x30, 0x3e, 0x30, 0x0c, 0x06, 0x03, 0x55, 0x1d, 0x13,
            0x01, 0x01, 0xff, 0x04, 0x02, 0x30, 0x00, 0x30, 0x2e, 0x06, 0x03, 0x55, 0x1d, 0x11, 0x04, 0x27, 0x30, 0x25,
            0x82, 0x12, 0x72, 0x61, 0x64, 0x69, 0x75, 0x73, 0x2e, 0x65, 0x78, 0x61, 0x6d, 0x70, 0x6c, 0x65, 0x2e, 0x65,
            0x64, 0x75, 0x82, 0x0f, 0x61, 0x6c, 0x74, 0x2e, 0x65, 0x78, 0x61, 0x6d, 0x70, 0x6c, 0x65, 0x2e, 0x65, 0x64,
            0x75, 0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02, 0x03, 0x48, 0x00, 0x30, 0x45,
            0x02, 0x21, 0x00, 0xe6, 0xa8, 0x0f, 0x6b, 0x39, 0xe3, 0x6b, 0x8f, 0x77, 0x8e, 0x9f, 0x46, 0xc7, 0x43, 0x53,
            0x6e, 0x0d, 0x1f, 0xaa, 0xba, 0xd2, 0x3d, 0xce, 0x0a, 0x7c, 0xfa, 0xa8, 0x26, 0xb3, 0x6c, 0xc4, 0xd5, 0x02,
            0x20, 0x1d, 0x39, 0xbd, 0xcf, 0x1c, 0xc7, 0x86, 0xe6, 0x08, 0xee, 0xf8, 0x8f, 0xe7, 0x06, 0x22, 0x08, 0x73,
            0x19, 0xde, 0x4f, 0xaa, 0xba, 0x21, 0x48, 0x97, 0x57, 0x8e, 0xe0, 0x62, 0x50, 0xa1, 0x13,
        ];
        let info = inspect(LEAF_DER, None).unwrap();
        assert!(!info.is_ca);
        assert!(!info.self_signed);
        assert_eq!(info.subject_cn.as_deref(), Some("radius.example.edu"));
        assert_eq!(info.issuer_cn.as_deref(), Some("Test CA"));
        assert_eq!(info.dns_names, vec!["radius.example.edu", "alt.example.edu"]);
        let json = serde_json::to_value(&info).unwrap();
        assert_eq!(json["dns_names"], serde_json::json!(["radius.example.edu", "alt.example.edu"]));
        assert_eq!(json["self_signed"], serde_json::json!(false));
    }

    #[test]
    fn subject_email_is_the_last_resort() {
        let info = inspect(&fixture("subject-email.pem"), None).unwrap();
        assert_eq!(info.email.as_deref(), Some("sam@subject.example"));
    }

    #[test]
    fn unrecognised_data_is_not_found() {
        assert_eq!(inspect(b"hello world", None).unwrap_err(), Fail::not_found());
        assert_eq!(
            inspect(b"-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n", None).unwrap_err(),
            Fail::not_found()
        );
    }
}
