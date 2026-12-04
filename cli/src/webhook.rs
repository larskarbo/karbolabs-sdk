use std::time::Duration;

use serde_json::Value;

pub fn parse_headers(raw_headers: &[String]) -> Result<Vec<(String, String)>, String> {
    let mut out = Vec::with_capacity(raw_headers.len());
    for raw in raw_headers {
        let Some((k, v)) = raw.split_once(':') else {
            return Err(format!("invalid header {raw:?}; expected 'Name: Value'"));
        };
        out.push((k.trim().to_string(), v.trim().to_string()));
    }
    Ok(out)
}

pub async fn post_json(
    url: String,
    payload: Value,
    headers: Vec<(String, String)>,
) -> Result<u16, String> {
    tokio::task::spawn_blocking(move || {
        let agent = ureq::AgentBuilder::new()
            .timeout(Duration::from_secs(8))
            .build();
        let mut req = agent
            .post(&url)
            .set("Content-Type", "application/json")
            .set("User-Agent", concat!("karbolabs-cli/", env!("CARGO_PKG_VERSION")));
        for (k, v) in &headers {
            req = req.set(k, v);
        }
        let body = serde_json::to_string(&payload).unwrap_or_default();
        match req.send_string(&body) {
            Ok(resp) => Ok(resp.status()),
            Err(ureq::Error::Status(code, resp)) => {
                Err(format!("HTTP {code} {}", resp.status_text()))
            }
            Err(ureq::Error::Transport(t)) => Err(t.to_string()),
        }
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_parse_headers() {
        let h = parse_headers(&[
            "Authorization: Bearer abc".into(),
            "X-Test: 1:2".into(),
        ])
        .unwrap();
        assert_eq!(
            h,
            vec![
                ("Authorization".into(), "Bearer abc".into()),
                ("X-Test".into(), "1:2".into()),
            ]
        );
        assert!(parse_headers(&["MissingColon".into()]).is_err());
    }
}
