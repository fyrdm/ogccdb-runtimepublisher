#pragma once
// Which tiles the engine holds and shows. The runtime says each frame which
// tiles cover the view; uploading them to the engine takes time, so this keeps
// shown tiles on screen until the new tiles that overlap them are all uploaded
// (no holes, no overlaps), region by region, and drops the hidden tiles that
// were seen longest ago.
// Plain C++ with no engine types, so it is unit-tested with the runtime.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace OgcCdb {

struct TileKey {
    int Lat = 0, Lon = 0, Lod = 0, U = 0, R = 0;  // geocell, LOD and tile indices

    bool operator==(const TileKey& O) const {
        return Lat == O.Lat && Lon == O.Lon && Lod == O.Lod && U == O.U && R == O.R;
    }
};

// True if `A` is `B` or covers it at a coarser LOD: the same geocell, and for
// LOD 0 and finer the quadtree ancestor (U and R halve per LOD); a tile of a
// negative LOD covers its whole geocell (CDB 1.3 Vol 1 §7.1.2.3).
inline bool Covers(const TileKey& A, const TileKey& B) {
    if (A.Lat != B.Lat || A.Lon != B.Lon || A.Lod > B.Lod) return false;
    if (A.Lod < 0) return true;
    const int Shift = B.Lod - A.Lod;
    return (B.U >> Shift) == A.U && (B.R >> Shift) == A.R;
}
inline bool Overlaps(const TileKey& A, const TileKey& B) { return Covers(A, B) || Covers(B, A); }

struct TileKeyHash {
    std::size_t operator()(const TileKey& K) const {
        std::size_t H = 1469598103934665603ull;
        for (int V : {K.Lat, K.Lon, K.Lod, K.U, K.R}) {
            H ^= std::hash<int>()(V) + 0x9e3779b97f4a7c15ull + (H << 6) + (H >> 2);
        }
        return H;
    }
};

class TileResidency {
public:
    struct Changes {
        bool Switched = false;       // the shown set is now exactly the drawn set
        std::vector<TileKey> Show;   // uploaded tiles to make visible
        std::vector<TileKey> Hide;   // tiles to hide (kept for later)
        std::vector<TileKey> Evict;  // hidden tiles to destroy
    };

    explicit TileResidency(std::size_t InMaxHidden = 256) : MaxHidden(InMaxHidden) {}

    // Indices into `Drawn` of the tiles not uploaded yet, in order; at most
    // `MaxUploads` of them (all if MaxUploads <= 0).
    std::vector<std::size_t> Missing(const std::vector<TileKey>& Drawn, int MaxUploads) const {
        std::vector<std::size_t> Out;
        for (std::size_t i = 0; i < Drawn.size(); ++i) {
            if (MaxUploads > 0 && Out.size() >= static_cast<std::size_t>(MaxUploads)) break;
            if (!Tiles.count(Drawn[i])) Out.push_back(i);
        }
        return Out;
    }

    // Records a tile the engine has uploaded; it stays hidden until Apply() shows it.
    void Add(const TileKey& Key) { Tiles.emplace(Key, Entry{}); }

    // Call once per frame after the uploads. Drawn and shown tiles that overlap
    // form regions; a region switches to its drawn tiles once all of them are
    // uploaded, otherwise it keeps its shown tiles. A drawn tile over a region
    // nothing shows yet appears as soon as it is uploaded, and a shown tile no
    // drawn tile overlaps (out of view) is hidden.
    Changes Apply(const std::vector<TileKey>& Drawn) {
        ++Frame;
        Changes C;
        const std::unordered_set<TileKey, TileKeyHash> Wanted(Drawn.begin(), Drawn.end());

        // Regions: union-find over the drawn and the shown tiles, joined where they overlap.
        std::vector<TileKey> Nodes(Wanted.begin(), Wanted.end());
        const std::size_t DrawnCount = Nodes.size();
        for (const auto& [Key, E] : Tiles) {
            if (E.Visible && !Wanted.count(Key)) Nodes.push_back(Key);
        }
        std::vector<std::size_t> Parent(Nodes.size());
        for (std::size_t i = 0; i < Parent.size(); ++i) Parent[i] = i;
        auto FindRoot = [&](std::size_t i) {
            while (Parent[i] != i) i = Parent[i] = Parent[Parent[i]];
            return i;
        };
        for (std::size_t i = 0; i < DrawnCount; ++i) {
            for (std::size_t j = DrawnCount; j < Nodes.size(); ++j) {
                if (Overlaps(Nodes[i], Nodes[j])) Parent[FindRoot(i)] = FindRoot(j);
            }
        }
        // A region is ready when every drawn tile in it is uploaded.
        std::vector<char> Ready(Nodes.size(), 1);
        for (std::size_t i = 0; i < DrawnCount; ++i) {
            if (!Tiles.count(Nodes[i])) Ready[FindRoot(i)] = 0;
        }
        std::unordered_map<TileKey, bool, TileKeyHash> ShowNow;
        C.Switched = true;
        for (std::size_t i = 0; i < Nodes.size(); ++i) {
            const bool IsDrawn = i < DrawnCount;
            const bool RegionReady = Ready[FindRoot(i)] != 0;
            if (IsDrawn && !RegionReady) C.Switched = false;
            ShowNow[Nodes[i]] = IsDrawn == RegionReady;  // drawn tiles of ready regions, shown tiles of waiting ones
        }

        for (auto& [Key, E] : Tiles) {
            const auto It = ShowNow.find(Key);
            const bool Show = It != ShowNow.end() && It->second;
            if (Show && !E.Visible) C.Show.push_back(Key);
            if (!Show && E.Visible) C.Hide.push_back(Key);
            E.Visible = Show;
            if (Show) E.LastShown = Frame;
        }
        // Drop the hidden tiles seen longest ago, but never one that is drawn
        // (it waits for the rest of its set).
        std::vector<std::pair<std::uint64_t, TileKey>> Hidden;
        for (const auto& [Key, E] : Tiles) {
            if (!E.Visible && !Wanted.count(Key)) Hidden.emplace_back(E.LastShown, Key);
        }
        if (Hidden.size() > MaxHidden) {
            const std::size_t Drop = Hidden.size() - MaxHidden;
            std::nth_element(Hidden.begin(), Hidden.begin() + static_cast<std::ptrdiff_t>(Drop) - 1, Hidden.end(),
                             [](const auto& A, const auto& B) { return A.first < B.first; });
            for (std::size_t i = 0; i < Drop; ++i) {
                C.Evict.push_back(Hidden[i].second);
                Tiles.erase(Hidden[i].second);
            }
        }
        return C;
    }

    bool IsUploaded(const TileKey& Key) const { return Tiles.count(Key) > 0; }
    bool IsShown(const TileKey& Key) const {
        const auto It = Tiles.find(Key);
        return It != Tiles.end() && It->second.Visible;
    }
    std::size_t UploadedCount() const { return Tiles.size(); }
    void Clear() { Tiles.clear(); }

private:
    struct Entry {
        bool Visible = false;
        std::uint64_t LastShown = 0;
    };
    std::unordered_map<TileKey, Entry, TileKeyHash> Tiles;
    std::uint64_t Frame = 0;
    std::size_t MaxHidden;
};

}  // namespace OgcCdb
