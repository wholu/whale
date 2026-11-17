# wgpu backend scaffold — KHÔNG ĐƯỢC BIÊN DỊCH

`wgpu_backend.rs` trong thư mục này là **bản nháp minh họa** cách dịch các quyết
định của `whale_gfx` sang API wgpu (`wgpu::TextureFormat`, `PresentMode`,
`Backends`, `Features`, ...). Nó **không** nằm trong `src/` hay `examples/`,
không được Cargo biên dịch, và **chưa từng được compile trong task này**.

Lý do: wgpu kéo cây dependency lớn (naga, hal, backends native) và làm chậm máy
yếu; phần logic cần test đã được tách sang core thuần Rust, zero dependency,
chạy offline. Khi cần backend thật, làm theo mục 5 của `../DESIGN.md`.

Mọi `TODO` trong file là chỗ cần lớp platform cung cấp raw window handle
(`raw-window-handle`) hoặc async runtime; đây là ranh giới có chủ đích, không
phải code thiếu sót.
