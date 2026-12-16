//! The payload of a scanned QR code: a Wi-Fi network (`WIFI:T:WPA;S:name;P:secret;;`) or plain text.

use serde::Serialize;

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(tag = "kind", rename_all = "lowercase")]
pub enum Payload {
    Wifi {
        ssid: String,
        security: Security,
        password: Option<String>,
        hidden: bool,
        #[serde(skip_serializing_if = "Option::is_none")]
        eap: Option<Eap>,
    },
    Text {
        text: String,
    },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Security {
    Wpa,
    Wep,
    Sae,
    Nopass,
    Eap,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize)]
pub struct Eap {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub method: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub anonymous_identity: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub identity: Option<String>,
}

impl Payload {
    pub fn from_text(text: &str) -> Self {
        parse_wifi(text).unwrap_or_else(|| Payload::Text { text: text.to_owned() })
    }
}

fn parse_wifi(text: &str) -> Option<Payload> {
    let prefix = text.get(..5)?;
    if !prefix.eq_ignore_ascii_case("WIFI:") {
        return None;
    }
    let fields = split_fields(&text[5..])?;
    let get = |key: &str| fields.iter().find(|(k, _)| k == key).map(|(_, v)| v.as_str());

    let ssid = unquote(get("S")?);
    if ssid.is_empty() {
        return None;
    }
    let password = get("P").map(unquote).filter(|p| !p.is_empty());
    let security = match get("T").map(str::trim) {
        None | Some("") => {
            if password.is_some() {
                Security::Wpa
            } else {
                Security::Nopass
            }
        }
        Some(kind) => security_of(kind)?,
    };
    let password = if security == Security::Nopass { None } else { password };
    let hidden = get("H").is_some_and(|h| h.trim().eq_ignore_ascii_case("true"));

    let eap = Eap {
        method: get("E").map(unquote).filter(|v| !v.is_empty()),
        anonymous_identity: get("A").map(unquote).filter(|v| !v.is_empty()),
        identity: get("I").map(unquote).filter(|v| !v.is_empty()),
    };
    let eap = (eap != Eap::default()).then_some(eap);

    Some(Payload::Wifi { ssid, security, password, hidden, eap })
}

fn security_of(kind: &str) -> Option<Security> {
    let upper = kind.to_ascii_uppercase();
    if upper.contains("EAP") {
        Some(Security::Eap)
    } else if upper == "NOPASS" {
        Some(Security::Nopass)
    } else if upper.contains("SAE") || (upper.contains("WPA3") && !upper.contains("WPA2")) {
        Some(Security::Sae)
    } else if upper.contains("WPA") {
        Some(Security::Wpa)
    } else if upper.contains("WEP") {
        Some(Security::Wep)
    } else {
        None
    }
}

fn unquote(value: &str) -> String {
    match value.strip_prefix('"').and_then(|v| v.strip_suffix('"')) {
        Some(inner) => inner.to_owned(),
        None => value.to_owned(),
    }
}

// `\` escapes only the characters the Wi-Fi QR format reserves; any other backslash stays literal.
fn split_fields(body: &str) -> Option<Vec<(String, String)>> {
    let mut fields = Vec::new();
    let mut chars = body.chars().peekable();
    loop {
        if chars.peek().is_none() {
            return Some(fields);
        }
        if chars.peek() == Some(&';') {
            return Some(fields);
        }
        let mut key = String::new();
        loop {
            match chars.next()? {
                ':' => break,
                ';' => return None,
                c => key.push(c),
            }
        }
        if key.is_empty() {
            return None;
        }
        let mut value = String::new();
        loop {
            match chars.next() {
                None | Some(';') => break,
                Some('\\') => match chars.peek() {
                    Some(&c) if matches!(c, '\\' | ';' | ',' | ':' | '"') => {
                        value.push(c);
                        chars.next();
                    }
                    _ => value.push('\\'),
                },
                Some(c) => value.push(c),
            }
        }
        fields.push((key, value));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn wifi(text: &str) -> (String, Security, Option<String>, bool, Option<Eap>) {
        match Payload::from_text(text) {
            Payload::Wifi { ssid, security, password, hidden, eap } => (ssid, security, password, hidden, eap),
            Payload::Text { .. } => panic!("not wifi: {text}"),
        }
    }

    #[test]
    fn plain_wpa() {
        let (ssid, security, password, hidden, eap) = wifi("WIFI:T:WPA;S:campus;P:hunter22;;");
        assert_eq!(
            (ssid.as_str(), security, password.as_deref(), hidden),
            ("campus", Security::Wpa, Some("hunter22"), false)
        );
        assert_eq!(eap, None);
    }

    #[test]
    fn field_order_is_free() {
        let a = wifi("WIFI:S:net;P:pw;T:WPA;H:true;;");
        let b = wifi("WIFI:H:true;T:WPA;P:pw;S:net;;");
        assert_eq!(a, b);
        assert!(a.3);
    }

    #[test]
    fn escapes_are_removed() {
        let (ssid, _, password, _, _) = wifi(r#"WIFI:T:WPA;S:a\;b\,c\:d\\e\"f;P:p\;w;;"#);
        assert_eq!(ssid, r#"a;b,c:d\e"f"#);
        assert_eq!(password.as_deref(), Some("p;w"));
    }

    #[test]
    fn other_backslashes_stay() {
        let (ssid, ..) = wifi(r"WIFI:T:WPA;S:a\nb;P:x;;");
        assert_eq!(ssid, r"a\nb");
    }

    #[test]
    fn quoted_values_lose_their_quotes() {
        let (ssid, _, password, ..) = wifi(r#"WIFI:T:WPA;S:"1234abcd";P:"deadbeef";;"#);
        assert_eq!(ssid, "1234abcd");
        assert_eq!(password.as_deref(), Some("deadbeef"));
    }

    #[test]
    fn unquoted_hex_looking_ssid_is_literal() {
        let (ssid, ..) = wifi("WIFI:T:WPA;S:1234abcd;P:x;;");
        assert_eq!(ssid, "1234abcd");
    }

    #[test]
    fn missing_password_is_open() {
        let (_, security, password, ..) = wifi("WIFI:T:nopass;S:cafe;;");
        assert_eq!((security, password), (Security::Nopass, None));
        let (_, security, password, ..) = wifi("WIFI:S:cafe;;");
        assert_eq!((security, password), (Security::Nopass, None));
    }

    #[test]
    fn missing_type_with_password_is_wpa() {
        let (_, security, ..) = wifi("WIFI:S:cafe;P:pw;;");
        assert_eq!(security, Security::Wpa);
    }

    #[test]
    fn nopass_drops_a_stray_password() {
        let (_, security, password, ..) = wifi("WIFI:T:nopass;S:cafe;P:pw;;");
        assert_eq!((security, password), (Security::Nopass, None));
    }

    #[test]
    fn security_types() {
        for (t, want) in [
            ("WPA", Security::Wpa),
            ("WPA2", Security::Wpa),
            ("WPA2-PSK", Security::Wpa),
            ("WPA/WPA2", Security::Wpa),
            ("WPA2/WPA3", Security::Wpa),
            ("WPA3", Security::Sae),
            ("SAE", Security::Sae),
            ("sae", Security::Sae),
            ("WEP", Security::Wep),
            ("WPA2-EAP", Security::Eap),
            ("WPA-EAP", Security::Eap),
            ("WPA3-EAP", Security::Eap),
            ("nopass", Security::Nopass),
        ] {
            let (_, security, ..) = wifi(&format!("WIFI:T:{t};S:n;P:p;;"));
            assert_eq!(security, want, "T:{t}");
        }
    }

    #[test]
    fn unknown_security_type_is_text() {
        assert!(matches!(Payload::from_text("WIFI:T:OWE-FUTURE;S:n;P:p;;"), Payload::Text { .. }));
    }

    #[test]
    fn hidden_flag() {
        assert!(wifi("WIFI:T:WPA;S:n;P:p;H:true;;").3);
        assert!(!wifi("WIFI:T:WPA;S:n;P:p;H:false;;").3);
        assert!(!wifi("WIFI:T:WPA;S:n;P:p;;").3);
    }

    #[test]
    fn enterprise_fields() {
        let (_, security, password, _, eap) =
            wifi("WIFI:T:WPA2-EAP;S:eduroam;E:PEAP;A:anon@uni.example;I:ada@uni.example;P:pw;;");
        assert_eq!(security, Security::Eap);
        assert_eq!(password.as_deref(), Some("pw"));
        assert_eq!(
            eap,
            Some(Eap {
                method: Some("PEAP".into()),
                anonymous_identity: Some("anon@uni.example".into()),
                identity: Some("ada@uni.example".into()),
            })
        );
    }

    #[test]
    fn unknown_fields_are_ignored() {
        let (ssid, security, ..) = wifi("WIFI:T:WPA;S:n;P:p;PH2:MSCHAPV2;X:y;;");
        assert_eq!((ssid.as_str(), security), ("n", Security::Wpa));
    }

    #[test]
    fn prefix_is_case_insensitive_and_the_last_terminator_optional() {
        let (ssid, ..) = wifi("wifi:T:WPA;S:n;P:p");
        assert_eq!(ssid, "n");
    }

    #[test]
    fn malformed_payloads_are_text() {
        for text in [
            "WIFI:",
            "WIFI:;;",
            "WIFI:T:WPA;P:p;;",
            "WIFI:T:WPA;S:;P:p;;",
            "WIFI:T;S:n;;",
            "WIFI:S",
            "WIFI::x;S:n;;",
            "https://example.org",
            "",
        ] {
            assert_eq!(Payload::from_text(text), Payload::Text { text: text.to_owned() }, "{text:?}");
        }
    }

    #[test]
    fn json_shape() {
        let json = serde_json::to_value(Payload::from_text("WIFI:T:WPA;S:n;P:p;H:true;;")).unwrap();
        assert_eq!(json, serde_json::json!({"kind":"wifi","ssid":"n","security":"wpa","password":"p","hidden":true}));
        let json = serde_json::to_value(Payload::from_text("hello")).unwrap();
        assert_eq!(json, serde_json::json!({"kind":"text","text":"hello"}));
    }
}
