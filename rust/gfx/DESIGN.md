# whale-gfx — design note

## 1. Vai trò của wgpu (lớp "phiên dịch" đa nền tảng)

`wgpu` là một API đồ họa Rust an toàn, trung lập với nền tảng. Firefox dùng
wgpu làm nền tảng WebGPU; wgpu-core + naga đóng vai trò dịch shader và lệnh
sang `wgpu-hal`, rồi tới Vulkan (Linux/Windows/Android), Direct3D 12 (Windows),
Metal (macOS/iOS), OpenGL/ES (tương thích) hoặc `Backends::BROWSER_WEBGPU`
trong trình duyệt. Nói cách khác: **một API Rust → nhiều API đồ họa hệ thống**.

Trong thiết kế này wgpu là *backend*, không phải là nơi chứa quyết định:
toàn bộ phần "chọn adapter / format / present mode" được tách thành logic thuần
Rust ở crate `whale_gfx`, còn wgpu chỉ thực thi quyết định đó. Nhờ vậy cùng một
bộ luật chạy được trên mọi nền tảng và test được không cần GPU.

Tên các enum (`TextureFormat`, `PresentMode`, `AlphaMode`, `Backend`) cố tình
trùng tên public API của wgpu để bản dịch trong `scaffold/` là ánh xạ cơ học,
không phải code sao chép.

## 2. Ranh giới: cái gì được test, cái gì là scaffold

| Thành phần | Trạng thái | GPU? | Dependency |
| --- | --- | --- | --- |
| `src/adapter.rs` — model adapter, scoring, policy | **đã implement + test** | không | không |
| `src/capability.rs` — capability matrix + surface caps | **đã implement + test** | không | không |
| `src/format.rs`, `src/present.rs` — preference sequences | **đã implement + test** | không | không |
| `src/select.rs` — adapter/format/present/config resolution | **đã implement + test** | không | không |
| `src/traits.rs` — `Device`/`Surface`/`Pipeline` | **đã implement + test bằng mock** | không | không |
| `scaffold/wgpu_backend.rs` — ánh xạ sang `wgpu::*` | **SCAFFOLD, KHÔNG biên dịch** | có (khi dùng thật) | `wgpu` 30+ |

Lý do không bật wgpu trong `Cargo.toml`: wgpu kéo theo cây dependency rất lớn
(naga, hal, backends native) và làm chậm máy yếu; task cũng cho phép fallback
thuần Rust khi offline. Ở đây network có sẵn nhưng tôi chủ động giữ core
**zero-dependency** để `cargo test` chạy offline, nhanh và tái hiện được.
Phần scaffold được tách thành file `.rs` trong `scaffold/` (không phải `examples/`
hay `src/`), nên `cargo test` không bao giờ build nó.

## 3. Luật deterministic

1. **Adapter**: lọc cứng theo `required_features` và `min_texture_dimension_2d`,
   rồi xếp hạng theo tuple `(kind_rank, dimension_gap, backend_rank, stable_id)`.
   `stable_id` là khóa cuối cùng nên thứ tự tuyệt đối, không phụ thuộc thứ tự
   enumeration. Backend không có trong policy list bị xếp sau (không bị loại).
2. **Format**: duyệt `FormatPreference::sequence()` cố định, lấy format đầu tiên
   vừa được surface advertise vừa được capability matrix cho phép làm render
   attachment. Format depth không bao giờ nằm trong swapchain preference list.
3. **Present mode**: duyệt `PresentPreference::sequence()`; nếu capability list
   lạ không khớp, fallback tới mode có `fallback_rank` nhỏ nhất (`Fifo` trước).
4. **Alpha mode**: `Opaque > PreMultiplied > PostMultiplied > Inherit`;
   `Inherit` xếp cuối vì phụ thuộc driver.
5. Mọi preference list đều là `&'static [T]`, không bao giờ sắp xếp theo input.

## 4. Capability matrix

`FormatUsageMatrix` là bảng tĩnh 8 format × 6 usage; `BackendFeatureMatrix` là
bảng tĩnh 5 backend × 6 feature. Đây là **bảng lập kế hoạch bảo thủ**, không
thay thế runtime query: backend thật phải giao (intersect) với
`adapter.features()` và `adapter.get_texture_format_features(...)` trước khi
tạo tài nguyên. `CAPABILITY_MATRIX_VERSION` tăng khi đổi bảng.

## 5. Cách promote scaffold thành backend thật

1. Tạo crate riêng `rust/gfx-wgpu/` (có `[workspace]` của nó) phụ thuộc
   `whale-gfx` (path) + `wgpu`.
2. Copy `scaffold/wgpu_backend.rs` vào `src/lib.rs` của crate đó, implement
   phần `TODO` lấy raw window handle từ lớp platform.
3. Ở runtime: enumerate adapter → `from_wgpu_adapter` → gọi
   `whale_gfx::resolve(...)` → dùng `RenderConfig` để tạo surface/pipeline.
4. Giữ nguyên core tests; thêm test tích hợp có GPU ở crate mới (tách riêng,
   không chạy trên máy yếu/CI offline).

## 6. Spec / provenance / test / measurement (theo yêu cầu)

| # | Spec ngắn | Provenance | Test | Measurement |
| --- | --- | --- | --- | --- |
| 1 | Adapter scoring deterministic, lọc cứng theo feature/limit | Viết mới; ý tưởng scoring là của riêng tác giả, không copy resources/ | `adapter::tests` (5) + `resolve_is_invariant_under_input_permutations` | xem mục 7 |
| 2 | Format/present/alpha selection có preference cố định, fallback an toàn | Viết mới; tên enum theo public wgpu API (API reference, không copy source) | `format::tests`, `present::tests`, `select::tests` (13) | xem mục 7 |
| 3 | Capability matrix tĩnh, exhaustive | Viết mới; bảng bảo thủ do tác giả định nghĩa | `capability::tests` (4) + `all_matrix_rows_are_covered_by_exhaustive_scan` | xem mục 7 |
| 4 | Trait `Device`/`Surface`/`Pipeline` tối thiểu, backend-agnostic | Viết mới; mock implementation trong test | `traits_are_usable_without_a_gpu` | xem mục 7 |
| 5 | Scaffold ánh xạ sang wgpu, KHÔNG biên dịch | Viết mới; tham chiếu public API wgpu 30 | không test (scaffold — xem mục 2) | 0 dòng được build |

**Provenance tổng:** không đọc, không sao chép, không sửa bất kỳ file nào trong
`resources/`, `samples/pbr/main.cpp`, hoặc root `Cargo.toml`. Không commit/push.

## 7. Measurement

Lần đo cuối (sau `cargo clean` của riêng package này, máy hiện tại):

| Chỉ số | Kết quả |
| --- | --- |
| Lệnh test | `cargo test -- --test-threads=2` (từ `rust/gfx/`) |
| Tổng test | **24 passed / 0 failed** (20 unit + 4 integration; 0 doc-test) |
| Thời gian chạy test (lib) | 0.08 s |
| Thời gian chạy test (integration) | 0.01 s |
| Clean build + test (wall clock) | ~7.14 s (compile 4.99 s) |
| `cargo fmt --all --check` | pass |
| `cargo clippy --all-targets -- -D warnings` | pass |
| Dependency runtime | **0** (`Cargo.toml` không có `[dependencies]`) |
| GPU thật | **không dùng**; mock device implement traits trong test |
| Diff stat | 15 file mới, +2072 dòng, 0 xóa |
| Scaffold được build | 0 dòng (`scaffold/` nằm ngoài `src/`) |

Ghi chú: `--parallel 2` trong yêu cầu không phải flag của `cargo test`; dùng
`-- --test-threads=2` (libtest) hoặc `RUST_TEST_THREADS=2` để giới hạn 2 luồng.
