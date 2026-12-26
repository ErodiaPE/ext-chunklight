// Native port of PocketMine-MP's block and sky light flood fill (pocketmine\world\light).
// The queue order and visited rules follow LightUpdate.php, so results are identical to the PHP version.
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

extern "C" {
#include "php.h"
#include "ext/standard/info.h"
#include "zend_exceptions.h"
}
#include "php_chunklight.h"

#undef min // defined by the Windows headers
#undef max

namespace {

constexpr int SECTION_BLOCKS = 4096;
constexpr int LIGHT_BYTES = 2048;
constexpr uint8_t VISITED = 1; // values from 2 up store the side a node was lit from

struct PhpException {}; // a PHP exception is already pending

inline int blockIndex(int x, int y, int z) {
	return ((x & 15) << 8) | ((z & 15) << 4) | (y & 15);
}

int lookup(HashTable *map, uint32_t state, int fallback, int minVal = 0, int maxVal = 15) {
	zval *value = zend_hash_index_find_deref(map, state);
	if (value == nullptr || Z_TYPE_P(value) == IS_NULL) {
		return fallback;
	}
	const zend_long raw = zval_get_long(value);
	if (EG(exception) != nullptr) {
		throw PhpException();
	}
	return static_cast<int>(std::clamp<zend_long>(raw, minVal, maxVal));
}

// Read-only view of a PalettedBlockArray: 32-bit words, no block crosses a word boundary.
struct Blocks {
	const char *words = nullptr;
	unsigned bits = 0;
	unsigned perWord = 0;
	std::vector<uint32_t> palette;

	static size_t wordBytes(unsigned bits) {
		switch (bits) {
			case 0: return 0;
			case 1: case 2: case 3: case 4: case 5: case 6: case 8: case 16: {
				const unsigned perWord = 32 / bits;
				return ((SECTION_BLOCKS + perWord - 1) / perWord) * 4;
			}
			default: throw std::invalid_argument("Invalid bits per block");
		}
	}

	void init(const char *data, unsigned bitsPerBlock) {
		words = data;
		bits = bitsPerBlock;
		perWord = bits != 0 ? 32 / bits : 0;
		if (palette.empty()) {
			throw std::invalid_argument("Block palette cannot be empty");
		}
	}

	size_t offset(int index) const {
		if (bits == 0) {
			return 0;
		}
		uint32_t word;
		std::memcpy(&word, words + (index / perWord) * 4, sizeof(word));
		const size_t result = (word >> ((index % perWord) * bits)) & ((1u << bits) - 1);
		return result < palette.size() ? result : 0;
	}
};

struct Section {
	const Blocks *blocks = nullptr;
	const std::vector<int> *filters = nullptr;
	int cx = 0, cy = 0, cz = 0;
	bool modified = false;
	uint8_t linked = 0;
	std::array<Section *, 6> neighbours{};
	std::array<uint8_t, LIGHT_BYTES> light{};
	std::array<uint8_t, SECTION_BLOCKS> spread{};
	std::array<uint8_t, SECTION_BLOCKS> removed{};

	int get(int index) const {
		return (light[index >> 1] >> ((index & 1) << 2)) & 15;
	}

	void set(int index, int level) {
		const int shift = (index & 1) << 2;
		light[index >> 1] = static_cast<uint8_t>((light[index >> 1] & ~(15 << shift)) | ((level & 15) << shift));
		modified = true;
	}
};

// Sides use the values of pocketmine\math\Facing: down, up, north, south, west, east. The opposite side is side ^ 1.
constexpr int OFFSETS[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};

class Propagation {
public:
	using Loader = std::function<Section *(int, int, int)>;

	explicit Propagation(Loader loader) : loader(std::move(loader)) {}

	Section *section(int cx, int cy, int cz) {
		if (hasLast && cx == lastCx && cy == lastCy && cz == lastCz) {
			return lastSection;
		}
		const auto key = std::make_tuple(cx, cy, cz);
		const auto found = sections.find(key);
		if (found != sections.end()) {
			hasLast = true;
			lastCx = cx; lastCy = cy; lastCz = cz; lastSection = found->second;
			return found->second;
		}
		Section *loaded = loader(cx, cy, cz);
		if (loaded != nullptr) {
			loaded->cx = cx;
			loaded->cy = cy;
			loaded->cz = cz;
		}
		sections.emplace(key, loaded);
		hasLast = true;
		lastCx = cx; lastCy = cy; lastCz = cz; lastSection = loaded;
		return loaded;
	}

	void setLight(int x, int y, int z, int level) {
		Section *target = section(x >> 4, y >> 4, z >> 4);
		if (target == nullptr) {
			return;
		}
		const int index = blockIndex(x, y, z);
		const int old = target->get(index);
		if (old == level) {
			return;
		}
		target->set(index, level);
		if (old < level) {
			target->spread[index] = VISITED;
			spreadQueue.push_back({target, index, 0});
		} else {
			target->removed[index] = VISITED;
			removalQueue.push_back({target, index, old});
		}
	}

	zend_long run() {
		zend_long touched = 0;
		for (size_t head = 0; head < removalQueue.size(); ++head, ++touched) {
			const Node node = removalQueue[head];
			for (int side = 0; side < 6; ++side) {
				int index;
				Section *next = step(node, side, index);
				if (next == nullptr) {
					continue;
				}
				const int current = next->get(index);
				if (current != 0 && current < node.level) {
					next->set(index, 0);
					if (next->removed[index] == 0) {
						next->removed[index] = VISITED;
						if (current > 1) {
							removalQueue.push_back({next, index, current});
						}
					}
				} else if (current >= node.level && next->spread[index] == 0) {
					next->spread[index] = VISITED;
					spreadQueue.push_back({next, index, 0});
				}
			}
		}
		for (size_t head = 0; head < spreadQueue.size(); ++head, ++touched) {
			const Node node = spreadQueue[head];
			const int from = node.section->spread[node.index] - 2;
			node.section->spread[node.index] = 0;
			const int level = node.section->get(node.index);
			if (level <= 0) {
				continue;
			}
			for (int side = 0; side < 6; ++side) {
				if (side == from) {
					continue;
				}
				int index;
				Section *next = step(node, side, index);
				if (next == nullptr) {
					continue;
				}
				const int potential = level - (*next->filters)[next->blocks->offset(index)];
				if (next->get(index) < potential) {
					next->set(index, potential);
					if (next->spread[index] == 0 && potential > 1) {
						next->spread[index] = static_cast<uint8_t>((side ^ 1) + 2);
						spreadQueue.push_back({next, index, 0});
					}
				}
			}
		}
		return touched;
	}

private:
	struct Node {
		Section *section;
		int index;
		int level;
	};

	Loader loader;
	std::map<std::tuple<int, int, int>, Section *> sections;
	std::deque<Node> removalQueue;
	std::deque<Node> spreadQueue;
	bool hasLast = false;
	int lastCx = 0, lastCy = 0, lastCz = 0;
	Section *lastSection = nullptr;

	Section *step(const Node &node, int side, int &index) {
		static constexpr int SHIFTS[6] = {0, 0, 4, 4, 8, 8};
		const int shift = SHIFTS[side];
		const int coordinate = (node.index >> shift) & 15;
		const bool positive = (side & 1) != 0;
		if (coordinate != (positive ? 15 : 0)) {
			index = node.index + (positive ? 1 << shift : -(1 << shift));
			return node.section;
		}
		index = node.index ^ (15 << shift);
		Section *current = node.section;
		if ((current->linked & (1 << side)) == 0) {
			current->neighbours[side] = section(current->cx + OFFSETS[side][0], current->cy + OFFSETS[side][1], current->cz + OFFSETS[side][2]);
			current->linked |= static_cast<uint8_t>(1 << side);
		}
		return current->neighbours[side];
	}
};

class Reader {
public:
	Reader(const char *data, size_t size) : data(data), size(size) {}

	const char *bytes(size_t length) {
		if (length > size - offset) {
			throw std::invalid_argument("Unexpected end of terrain data");
		}
		const char *result = data + offset;
		offset += length;
		return result;
	}

	uint8_t byte() { return static_cast<uint8_t>(*bytes(1)); }

	uint32_t bigEndianInt() {
		const auto *raw = reinterpret_cast<const uint8_t *>(bytes(4));
		return (uint32_t(raw[0]) << 24) | (uint32_t(raw[1]) << 16) | (uint32_t(raw[2]) << 8) | raw[3];
	}

private:
	const char *data;
	size_t size;
	size_t offset = 0;
};

struct Terrain {
	Blocks blocks;
	uint32_t emptyId = 0;
	bool hasLayers = false;
	std::vector<int> filters;
};

// Reads pocketmine\world\format\io\FastChunkSerializer data. Returns false if sections are missing or out of order.
bool readTerrain(Reader &in, std::vector<Terrain> &sections, int minSection) {
	in.byte(); // flags
	if (in.byte() != sections.size()) {
		return false;
	}
	for (size_t i = 0; i < sections.size(); ++i) {
		Terrain &section = sections[i];
		if (static_cast<int8_t>(in.byte()) != minSection + static_cast<int>(i)) {
			return false;
		}
		section.emptyId = in.bigEndianInt();
		const unsigned layers = in.byte();
		section.hasLayers = layers > 0;
		for (unsigned layer = 0; layer <= layers; ++layer) { // the biome array follows the block layers
			const unsigned bits = in.byte();
			const char *words = in.bytes(Blocks::wordBytes(bits));
			const uint32_t paletteBytes = in.bigEndianInt();
			const char *palette = in.bytes(paletteBytes);
			if (layer == 0 && section.hasLayers) {
				if ((paletteBytes & 3u) != 0) {
					throw std::invalid_argument("Invalid palette size");
				}
				section.blocks.palette.resize(paletteBytes / 4);
				if (!section.blocks.palette.empty()) {
					std::memcpy(section.blocks.palette.data(), palette, section.blocks.palette.size() * 4);
				}
				section.blocks.init(words, bits);
			}
		}
		if (!section.hasLayers) {
			section.blocks.palette.push_back(section.emptyId);
			section.blocks.init(nullptr, 0);
		}
	}
	return true;
}

void appendLight(std::string &out, const std::array<uint8_t, LIGHT_BYTES> &light) {
	const uint8_t first = light[0];
	if ((first == 0 || first == 0xff) && std::all_of(light.begin(), light.end(), [first](uint8_t v) { return v == first; })) {
		out.push_back(first == 0 ? '\x00' : '\x0f');
		return;
	}
	out.push_back('\xff');
	out.append(reinterpret_cast<const char *>(light.data()), light.size());
}

class ChunkLight {
public:
	ChunkLight(std::vector<Terrain> &terrain, int minSection) : terrain(terrain), minSection(minSection) {}

	std::string block(HashTable *emitters) {
		auto sections = makeSections();
		Propagation propagation(loader(sections));
		for (size_t i = 0; i < terrain.size(); ++i) {
			const Terrain &section = terrain[i];
			if (!section.hasLayers) {
				continue;
			}
			std::vector<int> levels;
			bool any = false;
			for (const uint32_t state : section.blocks.palette) {
				levels.push_back(lookup(emitters, state, 0));
				any = any || levels.back() > 0;
			}
			for (int index = 0; any && index < SECTION_BLOCKS; ++index) {
				const int level = levels[section.blocks.offset(index)];
				if (level > 0) {
					propagation.setLight(index >> 8, baseY(i) + (index & 15), (index >> 4) & 15, level);
				}
			}
		}
		propagation.run();
		return encode(sections);
	}

	std::string sky(HashTable *blockers, std::array<int16_t, 256> &heights) {
		const int minY = baseY(0);
		const int maxY = baseY(terrain.size());
		computeHeights(blockers, heights);

		auto sections = makeSections();
		const int highest = *std::max_element(heights.begin(), heights.end()) + 1;
		const int lowestClear = (highest >> 4) + ((highest & 15) != 0 ? 1 : 0);
		for (size_t i = 0; i < sections.size(); ++i) {
			sections[i].light.fill(minSection + static_cast<int>(i) < lowestClear ? 0 : 0xff);
		}

		struct Source { int x, y, z, level; };
		std::vector<Source> sources;
		for (int x = 0; x < 16; ++x) {
			for (int z = 0; z < 16; ++z) {
				const int height = heights[(z << 4) | x];
				if (height == maxY) {
					// Lit from above the world, which propagation does not check.
					const Section &top = sections.back();
					sources.push_back({x, height - 1, z, std::max(0, 15 - (*top.filters)[top.blocks->offset(blockIndex(x, height - 1, z))])});
					continue;
				}
				int adjacent = minY;
				if (x != 0) adjacent = std::max<int>(adjacent, heights[(z << 4) | (x - 1)]);
				if (x != 15) adjacent = std::max<int>(adjacent, heights[(z << 4) | (x + 1)]);
				if (z != 0) adjacent = std::max<int>(adjacent, heights[((z - 1) << 4) | x]);
				if (z != 15) adjacent = std::max<int>(adjacent, heights[((z + 1) << 4) | x]);
				const int end = std::max(height, adjacent - 2);
				for (int y = height; y <= end; ++y) {
					sources.push_back({x, y, z, 15});
				}
				for (int y = end + 1; y < std::min(lowestClear * 16, maxY); ++y) {
					sections[(y >> 4) - minSection].set(blockIndex(x, y, z), 15);
				}
			}
		}
		Propagation propagation(loader(sections));
		for (const Source &source : sources) {
			propagation.setLight(source.x, source.y, source.z, source.level);
		}
		propagation.run();
		return encode(sections);
	}

private:
	std::vector<Terrain> &terrain;
	const int minSection;

	int baseY(size_t section) const { return (minSection + static_cast<int>(section)) * 16; }

	std::vector<Section> makeSections() const {
		std::vector<Section> sections(terrain.size());
		for (size_t i = 0; i < sections.size(); ++i) {
			sections[i].blocks = &terrain[i].blocks;
			sections[i].filters = &terrain[i].filters;
		}
		return sections;
	}

	Propagation::Loader loader(std::vector<Section> &sections) const {
		return [this, &sections](int cx, int cy, int cz) -> Section * {
			const int index = cy - minSection;
			return cx == 0 && cz == 0 && index >= 0 && index < static_cast<int>(sections.size()) ? &sections[index] : nullptr;
		};
	}

	static std::string encode(const std::vector<Section> &sections) {
		std::string out;
		for (const Section &section : sections) {
			appendLight(out, section.light);
		}
		return out;
	}

	void computeHeights(HashTable *blockers, std::array<int16_t, 256> &heights) const {
		std::vector<std::vector<uint8_t>> blocking(terrain.size());
		for (size_t i = 0; i < terrain.size(); ++i) {
			for (const uint32_t state : terrain[i].blocks.palette) {
				blocking[i].push_back(zend_hash_index_find(blockers, state) != nullptr ? 1 : 0);
			}
		}
		for (int z = 0; z < 16; ++z) {
			for (int x = 0; x < 16; ++x) {
				int height = baseY(0);
				bool started = false; // the search starts at the highest block that is not empty
				for (int y = baseY(terrain.size()) - 1; y >= baseY(0); --y) {
					const size_t i = (y >> 4) - minSection;
					const Terrain &section = terrain[i];
					if (!started && !section.hasLayers) {
						y &= ~15; // skip the rest of this section
						continue;
					}
					const size_t offset = section.blocks.offset(blockIndex(x, y, z));
					started = started || section.blocks.palette[offset] != section.emptyId;
					if (started && blocking[i][offset] != 0) {
						height = y + 1;
						break;
					}
				}
				heights[(z << 4) | x] = static_cast<int16_t>(height);
			}
		}
	}
};

// A section of a live world, copied on first use.
struct LiveSection {
	zend_string *words = nullptr;
	Blocks blocks;
	std::vector<int> filters;
	Section section;

	LiveSection() = default;
	~LiveSection() {
		if (words != nullptr) {
			zend_string_release(words);
		}
	}
	LiveSection(const LiveSection &) = delete;
	LiveSection &operator=(const LiveSection &) = delete;
};

zval *field(HashTable *fields, zend_ulong index, zend_uchar type) {
	zval *value = zend_hash_index_find_deref(fields, index);
	if (value == nullptr || Z_TYPE_P(value) != type) {
		throw std::invalid_argument("The section loader returned invalid data");
	}
	return value;
}

void readLiveSection(LiveSection &live, HashTable *fields, HashTable *lightFilters) {
	zval *light = field(fields, 0, IS_STRING);
	const zend_long bits = Z_LVAL_P(field(fields, 1, IS_LONG));
	zval *words = field(fields, 2, IS_STRING);
	zval *palette = field(fields, 3, IS_ARRAY);
	if (Z_STRLEN_P(light) != LIGHT_BYTES || bits < 0 || Z_STRLEN_P(words) != Blocks::wordBytes(static_cast<unsigned>(bits))) {
		throw std::invalid_argument("The section loader returned invalid data");
	}
	std::memcpy(live.section.light.data(), Z_STRVAL_P(light), LIGHT_BYTES);
	zval *entry;
	ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(palette), entry) {
		const zend_long stateVal = zval_get_long(entry);
		if (EG(exception) != nullptr) {
			throw PhpException();
		}
		live.blocks.palette.push_back(static_cast<uint32_t>(stateVal));
		live.filters.push_back(lookup(lightFilters, live.blocks.palette.back(), 1));
	} ZEND_HASH_FOREACH_END();
	live.words = zend_string_copy(Z_STR_P(words));
	live.blocks.init(ZSTR_VAL(live.words), static_cast<unsigned>(bits));
	live.section.blocks = &live.blocks;
	live.section.filters = &live.filters;
}

} // namespace

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_chunklight_calculate, 0, 6, IS_ARRAY, 1)
	ZEND_ARG_TYPE_INFO(0, terrain, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, minSubChunk, IS_LONG, 0)
	ZEND_ARG_TYPE_INFO(0, maxSubChunk, IS_LONG, 0)
	ZEND_ARG_TYPE_INFO(0, lightFilters, IS_ARRAY, 0)
	ZEND_ARG_TYPE_INFO(0, lightEmitters, IS_ARRAY, 0)
	ZEND_ARG_TYPE_INFO(0, directSkyLightBlockers, IS_ARRAY, 0)
ZEND_END_ARG_INFO()

PHP_FUNCTION(chunklight_calculate) {
	zend_string *terrain;
	zend_long minSection, maxSection;
	HashTable *filters, *emitters, *blockers;
	ZEND_PARSE_PARAMETERS_START(6, 6)
		Z_PARAM_STR(terrain)
		Z_PARAM_LONG(minSection)
		Z_PARAM_LONG(maxSection)
		Z_PARAM_ARRAY_HT(filters)
		Z_PARAM_ARRAY_HT(emitters)
		Z_PARAM_ARRAY_HT(blockers)
	ZEND_PARSE_PARAMETERS_END();
	if (minSection < -128 || maxSection > 127 || minSection > maxSection) {
		zend_argument_value_error(2, "must be a valid subchunk range together with argument #3 ($maxSubChunk)");
		RETURN_THROWS();
	}
	try {
		std::vector<Terrain> sections(static_cast<size_t>(maxSection - minSection + 1));
		Reader reader(ZSTR_VAL(terrain), ZSTR_LEN(terrain));
		if (!readTerrain(reader, sections, static_cast<int>(minSection))) {
			RETURN_NULL();
		}
		for (Terrain &section : sections) {
			for (const uint32_t state : section.blocks.palette) {
				section.filters.push_back(lookup(filters, state, 1));
			}
		}
		ChunkLight light(sections, static_cast<int>(minSection));
		std::array<int16_t, 256> heights;
		const std::string block = light.block(emitters);
		const std::string sky = light.sky(blockers, heights);

		array_init_size(return_value, 3);
		add_next_index_stringl(return_value, reinterpret_cast<const char *>(heights.data()), sizeof(heights));
		add_next_index_stringl(return_value, sky.data(), sky.size());
		add_next_index_stringl(return_value, block.data(), block.size());
	} catch (const PhpException &) {
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_value_error("%s", e.what());
		RETURN_THROWS();
	}
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_chunklight_propagate, 0, 3, IS_ARRAY, 0)
	ZEND_ARG_TYPE_INFO(0, nodes, IS_ARRAY, 0)
	ZEND_ARG_TYPE_INFO(0, lightFilters, IS_ARRAY, 0)
	ZEND_ARG_TYPE_INFO(0, sectionLoader, IS_CALLABLE, 0)
ZEND_END_ARG_INFO()

PHP_FUNCTION(chunklight_propagate) {
	HashTable *nodes, *filters;
	zend_fcall_info fci;
	zend_fcall_info_cache fcc;
	ZEND_PARSE_PARAMETERS_START(3, 3)
		Z_PARAM_ARRAY_HT(nodes)
		Z_PARAM_ARRAY_HT(filters)
		Z_PARAM_FUNC(fci, fcc)
	ZEND_PARSE_PARAMETERS_END();
	try {
		std::vector<std::unique_ptr<LiveSection>> loaded;
		Propagation propagation([&](int cx, int cy, int cz) -> Section * {
			struct ZvalGuard {
				zval value;
				ZvalGuard() { ZVAL_UNDEF(&value); }
				~ZvalGuard() { zval_ptr_dtor(&value); }
			} source;
			zval args[3];
			ZVAL_LONG(&args[0], cx);
			ZVAL_LONG(&args[1], cy);
			ZVAL_LONG(&args[2], cz);
			fci.params = args;
			fci.param_count = 3;
			fci.retval = &source.value;
			if (zend_call_function(&fci, &fcc) != SUCCESS || EG(exception) != nullptr) {
				throw PhpException();
			}
			zval *resolved = &source.value;
			ZVAL_DEREF(resolved);
			if (Z_TYPE_P(resolved) == IS_NULL) {
				return nullptr;
			}
			if (Z_TYPE_P(resolved) != IS_ARRAY) {
				throw std::invalid_argument("The section loader must return an array or null");
			}
			auto live = std::make_unique<LiveSection>();
			readLiveSection(*live, Z_ARRVAL_P(resolved), filters);
			loaded.push_back(std::move(live));
			return &loaded.back()->section;
		});

		struct PendingNode { int x, y, z, level; };
		std::vector<PendingNode> pending;
		std::map<std::tuple<int, int, int>, size_t> seenNodes;
		constexpr zend_long MIN_COORD = static_cast<zend_long>(INT_MIN) + 32;
		constexpr zend_long MAX_COORD = static_cast<zend_long>(INT_MAX) - 32;
		zval *node;
		ZEND_HASH_FOREACH_VAL(nodes, node) {
			ZVAL_DEREF(node);
			if (Z_TYPE_P(node) != IS_ARRAY) {
				throw std::invalid_argument("Light nodes must be arrays");
			}
			zend_long values[4];
			for (int i = 0; i < 4; ++i) {
				zval *value = zend_hash_index_find_deref(Z_ARRVAL_P(node), i);
				if (value == nullptr || Z_TYPE_P(value) != IS_LONG) {
					throw std::invalid_argument("Light nodes must contain x, y, z and a light level");
				}
				values[i] = Z_LVAL_P(value);
			}
			if (values[0] < MIN_COORD || values[0] > MAX_COORD ||
				values[1] < MIN_COORD || values[1] > MAX_COORD ||
				values[2] < MIN_COORD || values[2] > MAX_COORD) {
				throw std::invalid_argument("Light node coordinates are out of range");
			}
			if (values[3] < 0 || values[3] > 15) {
				throw std::invalid_argument("Light level must be between 0 and 15");
			}
			const int nx = static_cast<int>(values[0]);
			const int ny = static_cast<int>(values[1]);
			const int nz = static_cast<int>(values[2]);
			const int nl = static_cast<int>(values[3]);
			const auto [it, inserted] = seenNodes.emplace(std::make_tuple(nx, ny, nz), pending.size());
			if (inserted) {
				pending.push_back({nx, ny, nz, nl});
			} else {
				pending[it->second].level = nl;
			}
		} ZEND_HASH_FOREACH_END();
		for (const PendingNode &entry : pending) {
			propagation.setLight(entry.x, entry.y, entry.z, entry.level);
		}
		const zend_long touched = propagation.run();

		array_init_size(return_value, 2);
		add_next_index_long(return_value, touched);
		zval changes;
		array_init(&changes);
		for (const auto &live : loaded) {
			if (!live->section.modified) {
				continue;
			}
			zval change;
			array_init_size(&change, 4);
			add_next_index_long(&change, live->section.cx);
			add_next_index_long(&change, live->section.cy);
			add_next_index_long(&change, live->section.cz);
			add_next_index_stringl(&change, reinterpret_cast<const char *>(live->section.light.data()), LIGHT_BYTES);
			add_next_index_zval(&changes, &change);
		}
		add_next_index_zval(return_value, &changes);
	} catch (const PhpException &) {
		if (EG(exception) == nullptr) {
			zend_throw_error(nullptr, "Failed to invoke section loader");
		}
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_value_error("%s", e.what());
		RETURN_THROWS();
	}
}

static const zend_function_entry chunklight_functions[] = {
	PHP_FE(chunklight_calculate, arginfo_chunklight_calculate)
	PHP_FE(chunklight_propagate, arginfo_chunklight_propagate)
	PHP_FE_END
};

PHP_MINFO_FUNCTION(chunklight) {
	php_info_print_table_start();
	php_info_print_table_row(2, "chunklight support", "enabled");
	php_info_print_table_row(2, "Version", PHP_CHUNKLIGHT_VERSION);
	php_info_print_table_end();
}

zend_module_entry chunklight_module_entry = {
	STANDARD_MODULE_HEADER,
	"chunklight",
	chunklight_functions,
	nullptr, nullptr, nullptr, nullptr,
	PHP_MINFO(chunklight),
	PHP_CHUNKLIGHT_VERSION,
	STANDARD_MODULE_PROPERTIES
};

#ifdef COMPILE_DL_CHUNKLIGHT
extern "C" {
ZEND_GET_MODULE(chunklight)
}
#endif
