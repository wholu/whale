#pragma once

// Encoded height-page provider seam.
//
// `PagedHeightfield` keeps a small in-memory page table (`store_`) for pages it created or
// edited. A provider is the authoritative source for every other page: the streaming layer
// reads encoded page bytes through this interface and decodes them off the main thread. The
// page payload format is the existing `HeightPage::encode()` blob, so magic, version and
// content hash are shared with the resident-set codec. Nothing about sampling changes.
//
// The filesystem implementation uses one file per `PageKey`:
//
//   <root>/page_l<level>_x<page_x>_z<page_z>.ehpage
//
// The name is a pure function of the key (no hashing, no locale-dependent formatting), so a
// cook run on one machine produces the same layout on another. Writes validate the payload with
// `HeightPage::decode`, write a sibling temporary file, flush its data, and atomically replace
// the final name. A concurrent read is serialized against a write, so it never observes a
// half-written page.

#include "whale/terrain/PagedHeightfield.h"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <vector>

namespace whale::terrain {

class PageProvider {
public:
    virtual ~PageProvider() = default;

    // Fills `out` with one encoded page for `key`. Returns false when the page is absent or
    // unreadable. Implementations may be called from worker threads, so they must be safe for
    // concurrent reads.
    [[nodiscard]] virtual bool read_page(const PageKey& key, std::vector<u8>& out) = 0;

    // Writes one encoded page. Returns false when the provider is read-only or the payload is
    // invalid. Called on the main thread by the save/write-back path.
    [[nodiscard]] virtual bool write_page(const PageKey& key, std::span<const u8> bytes) = 0;

    [[nodiscard]] virtual bool writable() const noexcept { return false; }
};

// Deterministic, locale-independent page file name for a key.
[[nodiscard]] std::string page_file_name(const PageKey& key);
[[nodiscard]] std::filesystem::path page_file_path(const std::filesystem::path& root,
                                                   const PageKey& key);
// Parses the layout produced by page_file_name. Returns false for any other name.
[[nodiscard]] bool parse_page_file_name(const std::string& name, PageKey& out);

class FileSystemPageProvider final : public PageProvider {
public:
    explicit FileSystemPageProvider(std::filesystem::path root);

    // Creates the root directory. Safe to call more than once.
    [[nodiscard]] bool initialize(std::string* error = nullptr);

    [[nodiscard]] bool read_page(const PageKey& key, std::vector<u8>& out) override;
    [[nodiscard]] bool write_page(const PageKey& key, std::span<const u8> bytes) override;
    [[nodiscard]] bool writable() const noexcept override { return true; }

    [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }
    // Counts files matching the page layout. Used by tools and tests, not by the frame path.
    [[nodiscard]] u32 page_count() const;

private:
    std::filesystem::path root_;
    // Readers run on the streamer workers; the main thread writes back dirty pages. A shared
    // lock prevents a read from observing the remove/replace window.
    mutable std::shared_mutex io_mutex_;
    std::atomic<u64> temporary_counter_{0};
};

} // namespace whale::terrain
