//! Authoritative game-server loop scaffold: rooms, client join/leave, position
//! snapshots and server-side input validation (anti-cheat).
//!
//! Spec:
//! * A [`Server`] owns bounded [`Room`]s; every client belongs to exactly one
//!   room. Room membership and snapshots are stored in `BTreeMap`s so their
//!   order (and therefore serialized bytes) is deterministic.
//! * Clients submit a target position with a monotonically increasing sequence
//!   number. [`validate_input`] rejects NaN/infinite positions, out-of-world
//!   positions, replays, impossible sequence gaps and teleport-speed cheats.
//!   Accepted inputs are clamped server-side: the client can never move more
//!   than `max_speed * dt * seq_delta` in one update.
//! * `Server::tick()` returns the snapshots due this tick. Two servers fed the
//!   same join/input/tick sequence produce byte-for-byte identical snapshots.
//! * Packets are decoded by [`decode_input`] with explicit length checks and
//!   fallible slice conversions — no unchecked indexing, no `unsafe`.
//!
//! Provenance: written from scratch for this scaffold, no external crate and no
//! third-party code. The whole crate is `#![forbid(unsafe_code)]`.

use std::collections::BTreeMap;
use std::fmt;

use crate::physics::Vec2;

/// Largest accepted client input packet, in bytes.
pub const MAX_PACKET_BYTES: usize = 64;
/// Fixed-size decoded input packet length.
pub const INPUT_PACKET_BYTES: usize = 32;
/// Default world half-extent used by anti-cheat bounds checks.
pub const DEFAULT_WORLD_HALF_EXTENT: f64 = 1_000.0;

/// Identifier assigned to a client by the server.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct ClientId(pub u64);

/// Errors returned by room/input operations.
#[derive(Clone, Debug, PartialEq)]
pub enum NetError {
    /// The client id is not known to the server.
    UnknownClient,
    /// The room has reached its capacity.
    RoomFull,
    /// The client is already in a room.
    AlreadyInRoom,
    /// The client is not in the expected room.
    NotInRoom,
    /// A position contained NaN or infinity.
    InvalidPosition,
    /// A position was outside the configured world bounds.
    OutOfBounds,
    /// A sequence number was not greater than the last accepted one.
    SeqReplay,
    /// A sequence number jumped forward too far to be plausible.
    SeqGapTooLarge,
    /// The requested move exceeded the maximum plausible speed.
    SpeedCheat,
    /// A packet was larger than [`MAX_PACKET_BYTES`].
    PacketTooLarge,
    /// A packet was truncated or had an invalid length.
    MalformedPacket,
}

impl fmt::Display for NetError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let msg = match self {
            NetError::UnknownClient => "unknown client",
            NetError::RoomFull => "room is full",
            NetError::AlreadyInRoom => "client already in a room",
            NetError::NotInRoom => "client not in room",
            NetError::InvalidPosition => "non-finite position",
            NetError::OutOfBounds => "position out of world bounds",
            NetError::SeqReplay => "sequence number replayed",
            NetError::SeqGapTooLarge => "sequence number gap too large",
            NetError::SpeedCheat => "movement speed exceeds limit",
            NetError::PacketTooLarge => "packet too large",
            NetError::MalformedPacket => "malformed packet",
        };
        f.write_str(msg)
    }
}

impl std::error::Error for NetError {}

/// Server tuning knobs. All values are validated on construction.
#[derive(Clone, Debug)]
pub struct ServerConfig {
    /// Fixed simulation / movement timestep in seconds.
    pub dt: f64,
    /// Maximum clients per room.
    pub max_players_per_room: usize,
    /// Maximum plausible client speed in world units/second.
    pub max_speed: f64,
    /// World half-extent for bounds checks.
    pub world_half_extent: f64,
    /// Emit a snapshot every N ticks.
    pub snapshot_interval: u64,
    /// Largest forward sequence jump accepted in one input.
    pub max_seq_gap: u64,
}

impl Default for ServerConfig {
    fn default() -> Self {
        Self {
            dt: 1.0 / 60.0,
            max_players_per_room: 16,
            max_speed: 20.0,
            world_half_extent: DEFAULT_WORLD_HALF_EXTENT,
            snapshot_interval: 3,
            max_seq_gap: 32,
        }
    }
}

impl ServerConfig {
    /// Validate the configuration (panics on nonsensical values).
    pub fn validate(&self) {
        assert!(self.dt.is_finite() && self.dt > 0.0, "dt must be positive");
        assert!(self.max_players_per_room > 0, "room capacity must be > 0");
        assert!(self.max_speed.is_finite() && self.max_speed > 0.0, "max_speed must be positive");
        assert!(
            self.world_half_extent.is_finite() && self.world_half_extent > 0.0,
            "world_half_extent must be positive"
        );
        assert!(self.snapshot_interval > 0, "snapshot_interval must be > 0");
        assert!(self.max_seq_gap > 0, "max_seq_gap must be > 0");
    }
}

/// Authoritative state for one player.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PlayerState {
    /// Last server-authoritative position.
    pub position: Vec2,
    /// Derived velocity (for snapshot interpolation).
    pub velocity: Vec2,
    /// Highest accepted client sequence number.
    pub seq: u64,
}

/// A client input message.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClientInput {
    /// Sending client.
    pub client: ClientId,
    /// Strictly increasing sequence number.
    pub seq: u64,
    /// Client-reported target position for this update.
    pub target: Vec2,
}

/// One player's entry in a snapshot.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PlayerSnapshot {
    /// Player id.
    pub client: ClientId,
    /// Authoritative position.
    pub position: Vec2,
    /// Authoritative velocity.
    pub velocity: Vec2,
    /// Last accepted sequence number.
    pub seq: u64,
}

/// A deterministic snapshot of one room.
#[derive(Clone, Debug, PartialEq)]
pub struct RoomSnapshot {
    /// Room id.
    pub room_id: u64,
    /// Server tick at which the snapshot was produced.
    pub tick: u64,
    /// Players sorted by [`ClientId`].
    pub players: Vec<PlayerSnapshot>,
}

/// A bounded game room.
#[derive(Clone, Debug)]
pub struct Room {
    /// Room id.
    pub id: u64,
    /// Current tick of the room (kept in lockstep with the server).
    pub tick: u64,
    players: BTreeMap<ClientId, PlayerState>,
    capacity: usize,
}

impl Room {
    fn new(id: u64, capacity: usize) -> Self {
        Self {
            id,
            tick: 0,
            players: BTreeMap::new(),
            capacity,
        }
    }

    /// Number of players currently in the room.
    pub fn player_count(&self) -> usize {
        self.players.len()
    }

    /// Borrow one player's authoritative state.
    pub fn player(&self, client: ClientId) -> Option<&PlayerState> {
        self.players.get(&client)
    }

    /// Maximum number of players this room accepts.
    pub fn capacity(&self) -> usize {
        self.capacity
    }

    /// Whether the room has no players.
    pub fn is_empty(&self) -> bool {
        self.players.is_empty()
    }

    /// Snapshot of this room, players sorted by id.
    pub fn snapshot(&self, room_tick: u64) -> RoomSnapshot {
        RoomSnapshot {
            room_id: self.id,
            tick: room_tick,
            players: self
                .players
                .iter()
                .map(|(&client, state)| PlayerSnapshot {
                    client,
                    position: state.position,
                    velocity: state.velocity,
                    seq: state.seq,
                })
                .collect(),
        }
    }
}

/// The authoritative server loop.
#[derive(Clone, Debug)]
pub struct Server {
    /// Tuning knobs (validated at construction).
    pub config: ServerConfig,
    rooms: BTreeMap<u64, Room>,
    client_room: BTreeMap<ClientId, u64>,
    next_client: u64,
    tick: u64,
    rejected_inputs: u64,
}

impl Server {
    /// Create a server with the given configuration.
    pub fn new(config: ServerConfig) -> Self {
        config.validate();
        Self {
            config,
            rooms: BTreeMap::new(),
            client_room: BTreeMap::new(),
            next_client: 1,
            tick: 0,
            rejected_inputs: 0,
        }
    }

    /// Create a server with default configuration.
    pub fn with_defaults() -> Self {
        Self::new(ServerConfig::default())
    }

    /// Current server tick (read-only).
    pub fn current_tick(&self) -> u64 {
        self.tick
    }

    /// Number of rooms (including empty ones, which are pruned on leave).
    pub fn room_count(&self) -> usize {
        self.rooms.len()
    }

    /// Number of connected clients.
    pub fn client_count(&self) -> usize {
        self.client_room.len()
    }

    /// Number of inputs rejected by anti-cheat.
    pub fn rejected_inputs(&self) -> u64 {
        self.rejected_inputs
    }

    /// Borrow a room.
    pub fn room(&self, room_id: u64) -> Option<&Room> {
        self.rooms.get(&room_id)
    }

    /// Join a room, creating it if needed. Returns the assigned client id.
    pub fn join(&mut self, room_id: u64) -> Result<ClientId, NetError> {
        let capacity = self.config.max_players_per_room;
        let room = self.rooms.entry(room_id).or_insert_with(|| Room::new(room_id, capacity));
        if room.player_count() >= capacity {
            return Err(NetError::RoomFull);
        }
        let id = ClientId(self.next_client);
        self.next_client += 1;
        room.players.insert(
            id,
            PlayerState {
                position: Vec2::ZERO,
                velocity: Vec2::ZERO,
                seq: 0,
            },
        );
        self.client_room.insert(id, room_id);
        Ok(id)
    }

    /// Remove a client from its room; prune the room if it becomes empty.
    pub fn leave(&mut self, client: ClientId) -> Result<(), NetError> {
        let room_id = self.client_room.remove(&client).ok_or(NetError::UnknownClient)?;
        let remove_room;
        {
            let room = self.rooms.get_mut(&room_id).ok_or(NetError::NotInRoom)?;
            room.players.remove(&client);
            remove_room = room.is_empty();
        }
        if remove_room {
            self.rooms.remove(&room_id);
        }
        Ok(())
    }

    /// Validate and apply a client input. Invalid inputs never mutate state and
    /// increment the rejected counter.
    pub fn submit_input(&mut self, input: ClientInput) -> Result<(), NetError> {
        match self.apply_input(input) {
            Ok(()) => Ok(()),
            Err(err) => {
                self.rejected_inputs += 1;
                Err(err)
            }
        }
    }

    fn apply_input(&mut self, input: ClientInput) -> Result<(), NetError> {
        let room_id = *self.client_room.get(&input.client).ok_or(NetError::UnknownClient)?;
        let room = self.rooms.get_mut(&room_id).ok_or(NetError::NotInRoom)?;
        let state = room.players.get_mut(&input.client).ok_or(NetError::UnknownClient)?;
        validate_input(&self.config, state, &input)?;

        // Server-authoritative clamp: never allow more than the plausible move.
        let delta = input.target.sub(state.position);
        let allowed = self.config.max_speed * self.config.dt * (input.seq - state.seq) as f64;
        let dist = delta.length();
        let step = if dist > allowed && dist > 0.0 {
            delta.scale(allowed / dist)
        } else {
            delta
        };
        let new_position = state.position.add(step);
        state.velocity = step.scale(1.0 / self.config.dt);
        state.position = new_position;
        state.seq = input.seq;
        Ok(())
    }

    /// Validate then apply a raw network packet.
    pub fn submit_packet(&mut self, bytes: &[u8]) -> Result<(), NetError> {
        let input = decode_input(bytes)?;
        self.submit_input(input)
    }

    /// Advance one tick and return snapshots that are due.
    pub fn tick(&mut self) -> Vec<RoomSnapshot> {
        self.tick += 1;
        for room in self.rooms.values_mut() {
            room.tick = self.tick;
        }
        if self.tick % self.config.snapshot_interval != 0 {
            return Vec::new();
        }
        self.rooms
            .values()
            .map(|room| room.snapshot(self.tick))
            .collect()
    }

    /// Advance `n` ticks, returning every emitted snapshot in order.
    pub fn advance(&mut self, n: u64) -> Vec<RoomSnapshot> {
        let mut all = Vec::new();
        for _ in 0..n {
            all.extend(self.tick());
        }
        all
    }

    /// Snapshot a room on demand (uses the current server tick).
    pub fn snapshot(&self, room_id: u64) -> Option<RoomSnapshot> {
        self.rooms.get(&room_id).map(|room| room.snapshot(self.tick))
    }
}

/// Pure anti-cheat validation: returns `Ok(())` when an input is plausible.
/// Never mutates state, so it can be unit-tested and reused by a replay system.
pub fn validate_input(config: &ServerConfig, state: &PlayerState, input: &ClientInput) -> Result<(), NetError> {
    if !input.target.is_finite() {
        return Err(NetError::InvalidPosition);
    }
    let bound = config.world_half_extent;
    if input.target.x.abs() > bound || input.target.y.abs() > bound {
        return Err(NetError::OutOfBounds);
    }
    if input.seq <= state.seq {
        return Err(NetError::SeqReplay);
    }
    if input.seq - state.seq > config.max_seq_gap {
        return Err(NetError::SeqGapTooLarge);
    }
    let delta = input.target.sub(state.position);
    let allowed = config.max_speed * config.dt * (input.seq - state.seq) as f64;
    if delta.length() > allowed + 1e-9 {
        return Err(NetError::SpeedCheat);
    }
    Ok(())
}

/// Encode an input into the fixed-size wire format.
pub fn encode_input(input: &ClientInput) -> [u8; INPUT_PACKET_BYTES] {
    let mut buf = [0u8; INPUT_PACKET_BYTES];
    buf[0..8].copy_from_slice(&input.client.0.to_le_bytes());
    buf[8..16].copy_from_slice(&input.seq.to_le_bytes());
    buf[16..24].copy_from_slice(&input.target.x.to_le_bytes());
    buf[24..32].copy_from_slice(&input.target.y.to_le_bytes());
    buf
}

/// Decode a client input packet with explicit bounds checks and no `unsafe`.
///
/// Wire layout (little endian): `client: u64`, `seq: u64`, `x: f64`, `y: f64`.
pub fn decode_input(bytes: &[u8]) -> Result<ClientInput, NetError> {
    if bytes.len() > MAX_PACKET_BYTES {
        return Err(NetError::PacketTooLarge);
    }
    if bytes.len() != INPUT_PACKET_BYTES {
        return Err(NetError::MalformedPacket);
    }
    // `try_into` is fallible; these conversions can never panic or overflow.
    let client = u64::from_le_bytes(bytes[0..8].try_into().map_err(|_| NetError::MalformedPacket)?);
    let seq = u64::from_le_bytes(bytes[8..16].try_into().map_err(|_| NetError::MalformedPacket)?);
    let x = f64::from_le_bytes(bytes[16..24].try_into().map_err(|_| NetError::MalformedPacket)?);
    let y = f64::from_le_bytes(bytes[24..32].try_into().map_err(|_| NetError::MalformedPacket)?);
    Ok(ClientInput {
        client: ClientId(client),
        seq,
        target: Vec2::new(x, y),
    })
}
