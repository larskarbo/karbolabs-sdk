use serde::Serialize;
use uuid::Uuid;

pub const SERVICE_UUID: Uuid = Uuid::from_u128(0x4b4c0001_6b61_7262_6f6c_616273000000);
pub const RX_UUID: Uuid = Uuid::from_u128(0x4b4c0002_6b61_7262_6f6c_616273000000);
pub const TX_UUID: Uuid = Uuid::from_u128(0x4b4c0003_6b61_7262_6f6c_616273000000);
pub const DATA_UUID: Uuid = Uuid::from_u128(0x4b4c0004_6b61_7262_6f6c_616273000000);

pub const SOCKET_GUARDIAN_ADV_UUID: Uuid = Uuid::from_u128(0x4b4c0001_6b61_7262_6f6c_616273000000);
pub const BIT_GUARDIAN_ADV_UUID: Uuid = Uuid::from_u128(0x4b4c0101_6b61_7262_6f6c_616273000000);

pub const DEFAULT_SOCKETS: &[&str] = &[
    "4", "4.5", "5", "5.5", "6", "7", "8", "9", "10", "11", "12", "13",
];

#[derive(Debug, Clone, Copy)]
pub struct ProductInfo {
    pub id: u8,
    pub slug: &'static str,
    pub name: &'static str,
    pub advert_uuid: Uuid,
}

pub const PRODUCTS: &[ProductInfo] = &[
    ProductInfo {
        id: 1,
        slug: "socket-guardian",
        name: "Socket Guardian",
        advert_uuid: SOCKET_GUARDIAN_ADV_UUID,
    },
    ProductInfo {
        id: 2,
        slug: "bit-guardian",
        name: "Bit Guardian",
        advert_uuid: BIT_GUARDIAN_ADV_UUID,
    },
];

pub fn match_product(uuids: &[Uuid]) -> Option<ProductInfo> {
    for u in uuids {
        if let Some(p) = PRODUCTS.iter().find(|p| p.advert_uuid == *u) {
            return Some(*p);
        }
    }
    None
}

pub fn parse_bool(raw: &str) -> Result<bool, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "1" | "true" | "yes" | "on" => Ok(true),
        "0" | "false" | "no" | "off" => Ok(false),
        _ => Err(format!(
            "invalid boolean {raw:?}; expected on/off or true/false"
        )),
    }
}

pub fn parse_color(raw: &str) -> Result<u32, String> {
    let s = raw.trim().to_ascii_lowercase();
    let n = if let Some(hex) = s.strip_prefix('#') {
        u32::from_str_radix(hex, 16)
    } else if let Some(hex) = s.strip_prefix("0x") {
        u32::from_str_radix(hex, 16)
    } else if s.len() == 6 && s.chars().all(|c| c.is_ascii_hexdigit()) {
        u32::from_str_radix(&s, 16)
    } else {
        s.parse::<u32>()
    }
    .map_err(|_| format!("invalid color {raw:?}; expected #RRGGBB, 0xRRGGBB, or decimal int"))?;

    if n > 0xFF_FFFF {
        return Err(format!("color out of range 0x000000..0xFFFFFF: {raw:?}"));
    }
    Ok(n)
}

pub fn format_color(v: u64) -> String {
    format!("#{:06X}", v & 0xFF_FFFF)
}

pub fn parse_idle(raw: &str) -> Result<i64, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "off" => Ok(0),
        "rainbow" => Ok(1),
        "backlight" => Ok(2),
        "mystery" => Ok(3),
        other => other
            .parse::<i64>()
            .map_err(|_| format!("invalid idle mode {raw:?}; expected off, rainbow, backlight, mystery, or int")),
    }
}

pub fn idle_name(v: i64) -> String {
    match v {
        0 => "off".into(),
        1 => "rainbow".into(),
        2 => "backlight".into(),
        3 => "mystery".into(),
        n => n.to_string(),
    }
}

pub fn parse_place_sound(raw: &str) -> Result<i64, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "none" => Ok(0),
        "chime" => Ok(1),
        other => other
            .parse::<i64>()
            .map_err(|_| format!("invalid place sound {raw:?}; expected none, chime, or int")),
    }
}

pub fn place_sound_name(v: i64) -> String {
    match v {
        0 => "none".into(),
        1 => "chime".into(),
        n => n.to_string(),
    }
}

pub fn parse_remove_sound(raw: &str) -> Result<i64, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "none" => Ok(0),
        "tack" => Ok(1),
        other => other
            .parse::<i64>()
            .map_err(|_| format!("invalid remove sound {raw:?}; expected none, tack, or int")),
    }
}

pub fn remove_sound_name(v: i64) -> String {
    match v {
        0 => "none".into(),
        1 => "tack".into(),
        n => n.to_string(),
    }
}

pub fn parse_celebration(raw: &str) -> Result<i64, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "stop" => Ok(-1),
        "random" => Ok(0),
        "wave" => Ok(1),
        "twinkle" => Ok(2),
        "fireworks" => Ok(3),
        "fanfare" => Ok(4),
        "glissando" | "piano" => Ok(5),
        "none" => Ok(6),
        "mission-passed" | "mission_passed" => Ok(7),
        "power-cell" | "power_cell" => Ok(8),
        "lightsaber" => Ok(9),
        other => other.parse::<i64>().map_err(|_| {
            format!(
                "invalid celebration {raw:?}; expected random, wave, twinkle, fireworks, fanfare, glissando, none, mission-passed, power-cell, lightsaber, stop, or int"
            )
        }),
    }
}

pub fn celebration_name(v: i64) -> String {
    match v {
        -1 => "stop".into(),
        0 => "random".into(),
        1 => "wave".into(),
        2 => "twinkle".into(),
        3 => "fireworks".into(),
        4 => "fanfare".into(),
        5 => "glissando".into(),
        6 => "none".into(),
        7 => "mission-passed".into(),
        8 => "power-cell".into(),
        9 => "lightsaber".into(),
        n => n.to_string(),
    }
}

pub fn parse_startup(raw: &str) -> Result<i64, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "none" => Ok(0),
        "sunrise" => Ok(1),
        "strum" => Ok(2),
        "harp" => Ok(3),
        other => other
            .parse::<i64>()
            .map_err(|_| format!("invalid startup {raw:?}; expected none, sunrise, strum, harp, or int")),
    }
}

pub fn startup_name(v: i64) -> String {
    match v {
        0 => "none".into(),
        1 => "sunrise".into(),
        2 => "strum".into(),
        3 => "harp".into(),
        n => n.to_string(),
    }
}

pub fn parse_pulse_style(raw: &str) -> Result<i64, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "breathe" => Ok(0),
        "blink" => Ok(1),
        "heartbeat" => Ok(2),
        "solid" => Ok(3),
        "off" => Ok(4),
        other => other.parse::<i64>().map_err(|_| {
            format!("invalid pulse style {raw:?}; expected breathe, blink, heartbeat, solid, off, or int")
        }),
    }
}

pub fn pulse_style_name(v: i64) -> String {
    match v {
        0 => "breathe".into(),
        1 => "blink".into(),
        2 => "heartbeat".into(),
        3 => "solid".into(),
        4 => "off".into(),
        n => n.to_string(),
    }
}

pub fn parse_pulse_curve(raw: &str) -> Result<i64, String> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "sine" => Ok(0),
        "breath" => Ok(1),
        "triangle" => Ok(2),
        other => other
            .parse::<i64>()
            .map_err(|_| format!("invalid pulse curve {raw:?}; expected sine, breath, triangle, or int")),
    }
}

pub fn pulse_curve_name(v: i64) -> String {
    match v {
        0 => "sine".into(),
        1 => "breath".into(),
        2 => "triangle".into(),
        n => n.to_string(),
    }
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
pub struct SlotState {
    pub index: usize,
    pub label: String,
    pub present: bool,
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
pub struct DecodedSockets {
    pub mask: u32,
    pub total: usize,
    pub present_count: usize,
    pub present: Vec<String>,
    pub missing: Vec<String>,
    pub slots: Vec<SlotState>,
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
pub struct SocketChange {
    pub index: usize,
    pub socket: String,
    pub action: String,
    pub present: bool,
}

pub fn default_labels() -> Vec<String> {
    DEFAULT_SOCKETS.iter().map(|s| (*s).to_string()).collect()
}

pub fn decode_sockets(mask: u32, labels: &[String]) -> DecodedSockets {
    let mut present = Vec::new();
    let mut missing = Vec::new();
    let mut slots = Vec::with_capacity(labels.len());

    for (idx, label) in labels.iter().enumerate() {
        let is_present = ((mask >> idx) & 1) != 0;
        if is_present {
            present.push(label.clone());
        } else {
            missing.push(label.clone());
        }
        slots.push(SlotState {
            index: idx,
            label: label.clone(),
            present: is_present,
        });
    }

    DecodedSockets {
        mask,
        total: labels.len(),
        present_count: present.len(),
        present,
        missing,
        slots,
    }
}

pub fn encode_socket_mask(spec: &str, labels: &[String]) -> Result<u32, String> {
    let raw = spec.trim().to_ascii_lowercase();
    if raw == "all" {
        return Ok((1u32 << labels.len()) - 1);
    }
    if raw == "none" {
        return Ok(0);
    }
    if let Some(hex) = raw.strip_prefix("0x") {
        return u32::from_str_radix(hex, 16).map_err(|_| format!("invalid hex mask {spec:?}"));
    }
    if let Some(bin) = raw.strip_prefix("0b") {
        return u32::from_str_radix(bin, 2).map_err(|_| format!("invalid binary mask {spec:?}"));
    }

    let parts: Vec<String> = raw
        .split(',')
        .map(|p| p.trim().trim_end_matches("mm").to_string())
        .filter(|p| !p.is_empty())
        .collect();

    if !parts.is_empty() && parts.iter().all(|p| labels.iter().any(|l| l == p)) {
        let mut mask = 0u32;
        for p in &parts {
            if let Some(idx) = labels.iter().position(|l| l == p) {
                mask |= 1u32 << idx;
            }
        }
        return Ok(mask);
    }

    raw.parse::<u32>().map_err(|_| {
        format!(
            "invalid socket mask {spec:?}; use socket sizes like '10,12', 'all', or a bitmask like 0xFFF"
        )
    })
}

pub fn diff_masks(prev: u32, curr: u32, labels: &[String]) -> Vec<SocketChange> {
    let changed = prev ^ curr;
    let mut out = Vec::new();
    for (idx, label) in labels.iter().enumerate() {
        if ((changed >> idx) & 1) != 0 {
            let is_present = ((curr >> idx) & 1) != 0;
            out.push(SocketChange {
                index: idx,
                socket: label.clone(),
                action: if is_present { "returned" } else { "removed" }.to_string(),
                present: is_present,
            });
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_decode_and_diff() {
        let labels = default_labels();
        let full = 0xFFF;
        let no_10 = full & !(1 << 8);
        let d = decode_sockets(no_10, &labels);
        assert_eq!(d.present_count, 11);
        assert_eq!(d.missing, vec!["10"]);

        let removed = diff_masks(full, no_10, &labels);
        assert_eq!(removed.len(), 1);
        assert_eq!(removed[0].socket, "10");
        assert_eq!(removed[0].action, "removed");

        let back = diff_masks(no_10, full, &labels);
        assert_eq!(back[0].action, "returned");
    }

    #[test]
    fn test_encode_mask() {
        let labels = default_labels();
        assert_eq!(encode_socket_mask("all", &labels).unwrap(), 0xFFF);
        assert_eq!(encode_socket_mask("none", &labels).unwrap(), 0);
        assert_eq!(encode_socket_mask("10", &labels).unwrap(), 1 << 8);
        assert_eq!(
            encode_socket_mask("4,10mm,13", &labels).unwrap(),
            (1 << 0) | (1 << 8) | (1 << 11)
        );
        assert_eq!(encode_socket_mask("0x101", &labels).unwrap(), 0x101);
        assert!(encode_socket_mask("99mm", &labels).is_err());
    }

    #[test]
    fn test_colors_and_enums() {
        assert_eq!(parse_color("#ff8800").unwrap(), 0xFF8800);
        assert_eq!(parse_color("0x00ff00").unwrap(), 0x00FF00);
        assert_eq!(parse_color("123456").unwrap(), 0x123456);
        assert_eq!(parse_color("255").unwrap(), 255);
        assert_eq!(format_color(0x00AB12), "#00AB12");
        assert!(parse_color("#1000000").is_err());
        assert_eq!(parse_celebration("lightsaber").unwrap(), 9);
        assert_eq!(parse_celebration("mission-passed").unwrap(), 7);
        assert!(parse_bool("on").unwrap());
        assert!(!parse_bool("off").unwrap());
    }
}
