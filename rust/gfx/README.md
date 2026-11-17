# whale-gfx

Rust package độc lập (`[workspace]` riêng) cung cấp:

- logic chọn **adapter / swapchain format / present mode** deterministic,
  chạy **không cần GPU** và **không có dependency**;
- bảng **capability matrix** tĩnh cho format × usage và backend × feature;
- trait tối thiểu `Device` / `Surface` / `Pipeline` cho backend implement.

Phần wgpu (Vulkan/DX12/Metal/WebGPU) là **scaffold chưa biên dịch** ở
`scaffold/wgpu_backend.rs`. Xem `DESIGN.md` để biết ranh giới và provenance.

## Chạy test

Từ thư mục này:

```powershell
cargo test -- --test-threads=2
```

(`--parallel 2` không phải flag của Cargo; `--test-threads=2` là tương đương
cho libtest. Package này tự đứng workspace nên lệnh trên không build engine.)

Không sửa root `Cargo.toml`: package này **không** được thêm vào `members`.
