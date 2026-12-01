//! Generated `okaki.engine.v1` types (prost). No hand-written protocol types.

pub mod engine {
    pub mod v1 {
        // Generated code: lints here are upstream tonic/prost shape choices.
        #![allow(clippy::all, clippy::pedantic, clippy::nursery, dead_code)]
        include!(concat!(env!("OUT_DIR"), "/okaki.engine.v1.rs"));
    }
}

#[cfg(test)]
mod tests {
    use super::engine::v1::*;
    use prost::Message;

    #[test]
    fn handshake_roundtrips_through_wire_format() {
        let req = HandshakeRequest {
            proto_major: 1,
            proto_minor: 0,
            capability_bitmap: 0b101,
            build_version: "0.0.0".to_string(),
        };
        let bytes = req.encode_to_vec();
        let back = HandshakeRequest::decode(bytes.as_slice()).unwrap();
        assert_eq!(req, back);
    }

    #[test]
    fn admission_result_carries_a3_shape_fields() {
        let r = AdmissionResult {
            plan_id: "p1".into(),
            plan_digest: "a".repeat(64),
            execution_class: ExecutionClass::FullGpu as i32,
            ..Default::default()
        };
        assert_eq!(
            ExecutionClass::try_from(r.execution_class).unwrap(),
            ExecutionClass::FullGpu
        );
    }
}
