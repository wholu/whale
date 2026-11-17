//! Networking tests: join/leave, snapshot sync, invalid-input rejection.

use whale_physics_net::net::{
    decode_input, encode_input, ClientId, ClientInput, NetError, RoomSnapshot, Server, ServerConfig,
};
use whale_physics_net::physics::Vec2;

fn input(client: ClientId, seq: u64, x: f64, y: f64) -> ClientInput {
    ClientInput {
        client,
        seq,
        target: Vec2::new(x, y),
    }
}

fn test_config() -> ServerConfig {
    ServerConfig {
        snapshot_interval: 2,
        ..ServerConfig::default()
    }
}

fn drive_identical_servers() -> (Server, Server, Vec<ClientId>) {
    let mut a = Server::new(test_config());
    let mut b = Server::new(test_config());
    let ids: Vec<ClientId> = (0..3).map(|_| a.join(7).unwrap()).collect();
    for _ in 0..3 {
        b.join(7).unwrap();
    }
    (a, b, ids)
}

#[test]
fn client_join_and_leave_manages_rooms() {
    let mut server = Server::with_defaults();
    assert_eq!(server.room_count(), 0);

    let c1 = server.join(1).unwrap();
    let c2 = server.join(1).unwrap();
    let c3 = server.join(2).unwrap();
    assert_eq!(server.room_count(), 2);
    assert_eq!(server.client_count(), 3);
    assert_eq!(server.room(1).unwrap().player_count(), 2);
    assert_eq!(server.room(2).unwrap().player_count(), 1);

    assert_eq!(server.leave(c1), Ok(()));
    assert_eq!(server.room(1).unwrap().player_count(), 1);
    assert_eq!(server.leave(c2), Ok(()));
    assert_eq!(server.room_count(), 1, "empty room should be pruned");
    assert_eq!(server.leave(c3), Ok(()));
    assert_eq!(server.room_count(), 0);
    assert_eq!(server.client_count(), 0);

    assert_eq!(server.leave(c3), Err(NetError::UnknownClient));
}

#[test]
fn room_capacity_is_bounded() {
    let config = ServerConfig {
        max_players_per_room: 2,
        ..ServerConfig::default()
    };
    let mut server = Server::new(config);
    server.join(1).unwrap();
    server.join(1).unwrap();
    assert_eq!(server.join(1), Err(NetError::RoomFull));
    assert_eq!(server.room(1).unwrap().player_count(), 2);
}

#[test]
fn snapshots_are_deterministic_between_servers() {
    let (mut a, mut b, ids) = drive_identical_servers();
    // Feed the same sequence of valid inputs to both servers.
    for step in 1..=6u64 {
        for (i, &id) in ids.iter().enumerate() {
            let x = step as f64 * 0.1 + i as f64 * 0.05;
            let y = step as f64 * -0.05;
            a.submit_input(input(id, step, x, y)).unwrap();
            b.submit_input(input(id, step, x, y)).unwrap();
        }
        let sa = a.tick();
        let sb = b.tick();
        assert_eq!(sa, sb);
    }

    let snap_a: Vec<RoomSnapshot> = a.snapshot(7).into_iter().collect();
    let snap_b: Vec<RoomSnapshot> = b.snapshot(7).into_iter().collect();
    assert_eq!(snap_a, snap_b);
    // Players must be sorted by id in the snapshot.
    let p: Vec<u64> = snap_a[0].players.iter().map(|p| p.client.0).collect();
    assert!(p.windows(2).all(|w| w[0] < w[1]));
    assert_eq!(p, vec![ids[0].0, ids[1].0, ids[2].0]);
}

#[test]
fn invalid_inputs_are_rejected_without_mutating_state() {
    let mut server = Server::with_defaults();
    let client = server.join(1).unwrap();
    let before = *server.room(1).unwrap().player(client).unwrap();

    // Unknown client.
    assert_eq!(
        server.submit_input(input(ClientId(999), 1, 0.0, 0.0)),
        Err(NetError::UnknownClient)
    );
    // NaN / infinity.
    assert_eq!(
        server.submit_input(input(client, 1, f64::NAN, 0.0)),
        Err(NetError::InvalidPosition)
    );
    assert_eq!(
        server.submit_input(input(client, 1, f64::INFINITY, 0.0)),
        Err(NetError::InvalidPosition)
    );
    // Out of world bounds.
    assert_eq!(
        server.submit_input(input(client, 1, 1e9, 0.0)),
        Err(NetError::OutOfBounds)
    );
    // Teleport beyond max_speed * dt.
    assert_eq!(
        server.submit_input(input(client, 1, 100.0, 100.0)),
        Err(NetError::SpeedCheat)
    );
    // Sequence gap too large.
    assert_eq!(
        server.submit_input(input(client, 1000, 0.01, 0.0)),
        Err(NetError::SeqGapTooLarge)
    );
    assert_eq!(server.rejected_inputs(), 6);

    // A valid input still works, and replay of the same seq is rejected.
    server.submit_input(input(client, 1, 0.1, 0.0)).unwrap();
    assert_eq!(
        server.submit_input(input(client, 1, 0.2, 0.0)),
        Err(NetError::SeqReplay)
    );
    let after = *server.room(1).unwrap().player(client).unwrap();
    assert_eq!(before.seq, 0);
    assert_eq!(after.seq, 1);
    assert!(after.position.x > before.position.x);
}

#[test]
fn packet_decoding_rejects_oversize_and_malformed() {
    let input = input(ClientId(42), 5, 1.25, -2.5);
    let bytes = encode_input(&input);
    assert_eq!(decode_input(&bytes), Ok(input));
    assert_eq!(
        decode_input(&[0u8; 16]),
        Err(NetError::MalformedPacket)
    );
    let oversize = vec![0u8; whale_physics_net::net::MAX_PACKET_BYTES + 1];
    assert_eq!(
        decode_input(&oversize),
        Err(NetError::PacketTooLarge)
    );
}

#[test]
fn server_loop_keeps_memory_bounded_under_throughput() {
    let mut server = Server::with_defaults();
    for _ in 0..8 {
        server.join(42).unwrap();
    }
    let ids: Vec<ClientId> = (1..=8u64).map(ClientId).collect();
    let mut tick = 0u64;
    for round in 1..=500u64 {
        for (i, &id) in ids.iter().enumerate() {
            tick += 1;
            let x = (round as f64 * 0.01 + i as f64 * 0.001).sin() * 0.1;
            let y = (round as f64 * 0.01 + i as f64 * 0.001).cos() * 0.1 - 0.1;
            // Movement is small per tick, so inputs stay plausible.
            server.submit_input(input(id, tick, x, y)).unwrap();
        }
        let _snapshots = server.tick();
        assert!(server.room(42).unwrap().player_count() <= 8);
    }
    assert_eq!(server.client_count(), 8);
    assert_eq!(server.rejected_inputs(), 0);
}
