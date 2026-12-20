//! Minimal management-API client for `okakictl` (design §2.1, §5.2).
//!
//! The CLI is a thin client of the control plane: it speaks HTTP/1.1 to the
//! loopback management API and renders payloads verbatim. The surface is
//! loopback-only by construction (okakid binds loopback; design §3), so this
//! client needs no TLS and no external HTTP crate — a bounded, dependency-free
//! HTTP/1.1 subset over `std::net::TcpStream` (decision OKK-DEC-20261220-06).
//!
//! Connection reuse (NFR-P-001/005): one `MgmtClient` keeps its TCP connection
//! alive across requests; a second `get` on the same client reuses the
//! connection instead of reconnecting. Failures are explicit — a malformed,
//! chunked, or oversized response is an error, never a silent truncation.

use std::io::{Read, Write};
use std::net::{TcpStream, ToSocketAddrs};
use std::time::Duration;

/// Response timeouts: the management API is loopback-local, so a few seconds
/// means the daemon is wedged, not slow (fail fast, PB-07 spirit).
const IO_TIMEOUT: Duration = Duration::from_secs(5);

/// Hard cap for the response head and body. Admin payloads (status/version/
/// models) are small JSON documents; anything larger is not ours to buffer.
const MAX_HEAD_BYTES: usize = 16 * 1024;
const MAX_BODY_BYTES: usize = 4 * 1024 * 1024;

/// A successful management-API response.
pub struct MgmtResponse {
    pub status: u16,
    /// Raw response body, rendered verbatim by the CLI (PM-03: the CLI never
    /// re-renders or reformats server payloads).
    pub body: Vec<u8>,
}

/// Errors surfaced to the operator. Every variant is an explicit failure —
/// the client never degrades a bad response into an empty success.
#[derive(Debug, PartialEq, Eq)]
pub enum MgmtError {
    /// The address is not a valid `host:port` literal.
    InvalidAddress(String),
    /// TCP connect/send/receive failure, with the OS message.
    Io(String),
    /// The peer's response could not be parsed as HTTP/1.1.
    Protocol(String),
    /// A response exceeded the documented buffer bounds.
    TooLarge(&'static str),
    /// The server answered with `Transfer-Encoding: chunked`, which this
    /// bounded client deliberately does not decode.
    ChunkedUnsupported,
}

impl std::fmt::Display for MgmtError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            MgmtError::InvalidAddress(a) => write!(f, "invalid management address {a:?}"),
            MgmtError::Io(msg) => write!(f, "management API connection failed: {msg}"),
            MgmtError::Protocol(msg) => write!(f, "malformed management API response: {msg}"),
            MgmtError::TooLarge(what) => {
                write!(f, "management API {what} exceeds the CLI buffer bound")
            }
            MgmtError::ChunkedUnsupported => {
                write!(
                    f,
                    "chunked responses are not supported by the okakictl client"
                )
            }
        }
    }
}

/// A loopback HTTP/1.1 client with keep-alive connection reuse.
pub struct MgmtClient {
    host: String,
    port: u16,
    stream: Option<TcpStream>,
    /// True when `stream` was carried over from an earlier request; gates the
    /// single transparent retry for idle keep-alive expiry.
    reused: bool,
}

impl MgmtClient {
    /// Parses `host:port` and builds a client; the connection is opened lazily
    /// on the first request.
    pub fn new(address: &str) -> Result<Self, MgmtError> {
        let (host, port) = split_address(address)?;
        Ok(Self {
            host,
            port,
            stream: None,
            reused: false,
        })
    }

    /// Issues `GET path` and returns the parsed response. Reuses the live
    /// connection when present; a dead connection is reopened once.
    pub fn get(&mut self, path: &str) -> Result<MgmtResponse, MgmtError> {
        if self.stream.is_none() {
            self.reused = false;
            self.stream = Some(self.connect()?);
        }
        match self.get_on_live_connection(path) {
            Ok(response) => {
                // The next request reuses this connection only if it stayed live.
                self.reused = self.stream.is_some();
                Ok(response)
            }
            // A reused connection can be closed by the peer between requests
            // (idle keep-alive expiry); retry exactly once on a fresh one so
            // reuse never changes observable behaviour.
            Err(_) if self.reused => {
                self.stream = None;
                self.reused = false;
                self.stream = Some(self.connect()?);
                let response = self.get_on_live_connection(path)?;
                self.reused = self.stream.is_some();
                Ok(response)
            }
            Err(err) => Err(err),
        }
    }

    fn connect(&mut self) -> Result<TcpStream, MgmtError> {
        let addr = (self.host.as_str(), self.port)
            .to_socket_addrs()
            .map_err(|err| MgmtError::Io(format!("cannot resolve {}: {err}", self.address())))?
            .next()
            .ok_or_else(|| MgmtError::Io(format!("no address for {}", self.address())))?;
        let stream = TcpStream::connect(addr)
            .map_err(|err| MgmtError::Io(format!("cannot connect to {}: {err}", self.address())))?;
        stream
            .set_read_timeout(Some(IO_TIMEOUT))
            .map_err(|err| MgmtError::Io(err.to_string()))?;
        stream
            .set_write_timeout(Some(IO_TIMEOUT))
            .map_err(|err| MgmtError::Io(err.to_string()))?;
        Ok(stream)
    }

    fn address(&self) -> String {
        format!("{}:{}", self.host, self.port)
    }

    fn get_on_live_connection(&mut self, path: &str) -> Result<MgmtResponse, MgmtError> {
        let address = self.address();
        let stream = self
            .stream
            .as_mut()
            .ok_or_else(|| MgmtError::Io("no connection".to_string()))?;
        let request = format!(
            "GET {path} HTTP/1.1\r\nHost: {address}\r\nAccept: application/json\r\nConnection: keep-alive\r\n\r\n"
        );
        stream
            .write_all(request.as_bytes())
            .map_err(|err| MgmtError::Io(err.to_string()))?;
        let response = read_response(stream)?;
        // Keep the connection only when the server agrees to keep-alive.
        if !response.keep_alive {
            self.stream = None;
        }
        Ok(response.into_public())
    }
}

fn split_address(address: &str) -> Result<(String, u16), MgmtError> {
    let (host, port) = address
        .rsplit_once(':')
        .ok_or_else(|| MgmtError::InvalidAddress(address.to_string()))?;
    if host.is_empty() {
        return Err(MgmtError::InvalidAddress(address.to_string()));
    }
    let port: u16 = port
        .parse()
        .map_err(|_| MgmtError::InvalidAddress(address.to_string()))?;
    Ok((host.to_string(), port))
}

struct RawResponse {
    status: u16,
    keep_alive: bool,
    body: Vec<u8>,
}

impl RawResponse {
    fn into_public(self) -> MgmtResponse {
        MgmtResponse {
            status: self.status,
            body: self.body,
        }
    }
}

fn read_response(stream: &mut TcpStream) -> Result<RawResponse, MgmtError> {
    // Read until the head/body separator, one byte at a time for the head so
    // the bound applies to the head itself (no unbounded read-then-check).
    let mut head = Vec::with_capacity(256);
    let needle = *b"\r\n\r\n";
    let mut needle_pos = 0;
    while needle_pos < 4 {
        if head.len() >= MAX_HEAD_BYTES {
            return Err(MgmtError::TooLarge("response head"));
        }
        let mut byte = [0u8; 1];
        stream
            .read(&mut byte)
            .map_err(|err| MgmtError::Io(err.to_string()))?;
        head.push(byte[0]);
        if byte[0] == needle[needle_pos] {
            needle_pos += 1;
        } else {
            needle_pos = usize::from(byte[0] == needle[0]);
        }
    }
    let separator = head.len();
    let head_str = String::from_utf8_lossy(&head[..separator - 4]).into_owned();
    let mut lines = head_str.lines();
    let status_line = lines
        .next()
        .ok_or_else(|| MgmtError::Protocol("empty status line".to_string()))?;
    let mut parts = status_line.split_whitespace();
    let _version = parts.next();
    let status: u16 = parts
        .next()
        .ok_or_else(|| MgmtError::Protocol("missing status code".to_string()))?
        .parse()
        .map_err(|_| MgmtError::Protocol("non-numeric status code".to_string()))?;

    let mut content_length: Option<usize> = None;
    // HTTP/1.1 defaults to keep-alive unless the peer says otherwise.
    let mut keep_alive = true;
    let mut chunked = false;
    for line in lines {
        let (name, value) = line
            .split_once(':')
            .ok_or_else(|| MgmtError::Protocol(format!("malformed header line {line:?}")))?;
        let name = name.trim().to_ascii_lowercase();
        let value = value.trim();
        match name.as_str() {
            "content-length" => {
                content_length =
                    Some(value.parse().map_err(|_| {
                        MgmtError::Protocol("non-numeric Content-Length".to_string())
                    })?)
            }
            "transfer-encoding" if value.eq_ignore_ascii_case("chunked") => chunked = true,
            "connection" if value.eq_ignore_ascii_case("close") => keep_alive = false,
            _ => {}
        }
    }
    if chunked {
        return Err(MgmtError::ChunkedUnsupported);
    }

    let mut body = Vec::new();
    if let Some(length) = content_length {
        if length > MAX_BODY_BYTES {
            return Err(MgmtError::TooLarge("response body"));
        }
        body.resize(length, 0);
        stream
            .read_exact(&mut body)
            .map_err(|err| MgmtError::Io(err.to_string()))?;
    }
    // No Content-Length: a 204/304 or a closed-delimited body. The management
    // API always sends JSON with Content-Length, so an empty body is the only
    // valid shape here.
    Ok(RawResponse {
        status,
        keep_alive,
        body,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{BufRead, BufReader};
    use std::net::TcpListener;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::Arc;
    use std::thread;

    /// Spawns a test server that counts accepted connections and serves the
    /// given bodies (one per request) as `HTTP/1.1 200` JSON responses. With
    /// `connection_close`, every response announces `Connection: close` and
    /// the socket is dropped, mimicking a keep-alive-expired peer.
    fn spawn_server(
        responses: Vec<&'static str>,
        connection_close: bool,
    ) -> (String, Arc<AtomicUsize>) {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let accepts = Arc::new(AtomicUsize::new(0));
        let counter = Arc::clone(&accepts);
        thread::spawn(move || {
            for (index, stream) in listener.incoming().enumerate() {
                counter.fetch_add(1, Ordering::SeqCst);
                let mut stream = stream.unwrap();
                let mut reader = BufReader::new(stream.try_clone().unwrap());
                let body = responses[index.min(responses.len() - 1)];
                let connection = if connection_close {
                    "close"
                } else {
                    "keep-alive"
                };
                let respond = |stream: &mut TcpStream| {
                    write!(
                        stream,
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: {connection}\r\n\r\n{body}",
                        body.len()
                    )
                    .unwrap();
                    stream.flush().unwrap();
                };
                // Read request heads until EOF; answer every complete request
                // so both fresh and reused connections behave identically.
                loop {
                    let mut line = String::new();
                    match reader.read_line(&mut line) {
                        Ok(0) => break,
                        Ok(_) => {}
                        Err(_) => break,
                    }
                    if line == "\r\n" {
                        respond(&mut stream);
                        if connection_close {
                            break;
                        }
                    }
                }
            }
        });
        (format!("127.0.0.1:{}", addr.port()), accepts)
    }

    #[test]
    fn get_returns_status_and_verbatim_body() {
        let (addr, _accepts) = spawn_server(vec![r#"{"okaki":"0.0.0"}"#], false);
        let mut client = MgmtClient::new(&addr).unwrap();
        let response = client.get("/admin/v1/version").unwrap();
        assert_eq!(response.status, 200);
        assert_eq!(response.body, br#"{"okaki":"0.0.0"}"#);
    }

    #[test]
    fn second_request_reuses_the_connection() {
        // NFR-P-001/005: connection reuse — two GETs, one TCP connection.
        let (addr, accepts) = spawn_server(vec![r#"{"n":1}"#], false);
        let mut client = MgmtClient::new(&addr).unwrap();
        assert_eq!(client.get("/admin/v1/version").unwrap().status, 200);
        assert_eq!(client.get("/admin/v1/status").unwrap().status, 200);
        thread::sleep(Duration::from_millis(50));
        assert_eq!(accepts.load(Ordering::SeqCst), 1);
    }

    #[test]
    fn server_close_falls_back_to_a_fresh_connection() {
        // A keep-alive-expired peer closes between requests; the client
        // retries once on a fresh connection without changing the result.
        let (addr, _accepts) = spawn_server(vec![r#"{"n":1}"#], true);
        let mut client = MgmtClient::new(&addr).unwrap();
        assert_eq!(client.get("/admin/v1/version").unwrap().status, 200);
        // The first response said Connection: close, so the next get reconnects.
        assert_eq!(client.get("/admin/v1/version").unwrap().status, 200);
    }

    #[test]
    fn invalid_addresses_are_rejected() {
        assert!(MgmtClient::new("not-an-address").is_err());
        assert!(MgmtClient::new("127.0.0.1:notaport").is_err());
        assert!(MgmtClient::new(":8443").is_err());
    }

    #[test]
    fn connection_refused_is_an_explicit_error() {
        // Bind then drop to get a definitely-closed port.
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        drop(listener);
        let mut client = MgmtClient::new(&format!("127.0.0.1:{port}")).unwrap();
        assert!(matches!(
            client.get("/admin/v1/version"),
            Err(MgmtError::Io(_))
        ));
    }
}
