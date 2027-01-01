CC = gcc
CFLAGS = -Wall -Wextra -pedantic -Iinclude -Itests/unit -pthread
DEPFLAGS = -MMD -MP
LDFLAGS = -lcrypto -lz -llz4 -pthread

BIN_DIR = bin
OBJ_DIR = obj
SRC_DIR = src

SUPERPEER_SRC = $(SRC_DIR)/superpeer/superpeer.c

# Shared modules (objects in obj/, sources in src/common/)
COMMON_OBJS = \
	$(OBJ_DIR)/common/node.o \
	$(OBJ_DIR)/common/config.o \
	$(OBJ_DIR)/common/network.o \
	$(OBJ_DIR)/common/protocol.o \
	$(OBJ_DIR)/common/compression.o
SUPERPEER_OBJ = $(OBJ_DIR)/superpeer/superpeer.o
METADATA_OBJ = $(OBJ_DIR)/superpeer/metadata.o
SMR_OBJ = $(OBJ_DIR)/superpeer/smr.o
CHORD_OBJ = $(OBJ_DIR)/superpeer/chord.o
LFU_OBJ = $(OBJ_DIR)/superpeer/lfu.o
SUPERPEER_MAIN_OBJ = $(OBJ_DIR)/superpeer/main.o
PEER_MAIN_OBJ = $(OBJ_DIR)/peer/peer.o

# Peer file pipeline modules (CP2)
PEER_OBJS = \
	$(OBJ_DIR)/peer/upload.o \
	$(OBJ_DIR)/peer/download.o \
	$(OBJ_DIR)/peer/replica.o \
	$(OBJ_DIR)/peer/file_pipeline.o \
	$(OBJ_DIR)/peer/storage.o \
	$(OBJ_DIR)/peer/session.o

# Executables to build
TARGETS = $(BIN_DIR)/superpeer $(BIN_DIR)/node $(BIN_DIR)/client
TEST_NODE = $(BIN_DIR)/test_node
TEST_CONFIG = $(BIN_DIR)/test_config
TEST_SUPERPEER = $(BIN_DIR)/test_superpeer
TEST_METADATA = $(BIN_DIR)/test_metadata
TEST_COMPRESSION = $(BIN_DIR)/test_compression
TEST_FILE_PIPELINE = $(BIN_DIR)/test_file_pipeline
TEST_STORAGE = $(BIN_DIR)/test_storage
TEST_SESSION = $(BIN_DIR)/test_session
TEST_UPLOAD = $(BIN_DIR)/test_upload
TEST_DOWNLOAD = $(BIN_DIR)/test_download
TEST_CHUNK_WIRE = $(BIN_DIR)/test_chunk_wire
TEST_CHUNK_SERVICE = $(BIN_DIR)/test_chunk_service
TEST_CHORD = $(BIN_DIR)/test_chord
TEST_CHORD_RING = $(BIN_DIR)/test_chord_ring
TEST_SMR = $(BIN_DIR)/test_smr
TEST_2PC = $(BIN_DIR)/test_2pc
TEST_IST = $(BIN_DIR)/test_ist
TEST_LFU = $(BIN_DIR)/test_lfu
TEST_NETWORK = $(BIN_DIR)/test_network
TEST_UTILS_OBJ = $(OBJ_DIR)/tests/unit/utils/test_utils.o

# Default target: create directories and build everything
all: $(BIN_DIR) $(OBJ_DIR) $(TARGETS)

test: $(TEST_NODE) $(TEST_CONFIG) $(TEST_SUPERPEER) $(TEST_METADATA) $(TEST_COMPRESSION) $(TEST_FILE_PIPELINE) $(TEST_STORAGE) $(TEST_SESSION) $(TEST_UPLOAD) $(TEST_DOWNLOAD) $(TEST_CHUNK_WIRE) $(TEST_CHUNK_SERVICE) $(TEST_CHORD) $(TEST_CHORD_RING) $(TEST_SMR) $(TEST_2PC) $(TEST_IST) $(TEST_LFU) $(TEST_NETWORK)
	$(TEST_NODE)
	$(TEST_CONFIG)
	$(TEST_SUPERPEER)
	$(TEST_METADATA)
	$(TEST_COMPRESSION)
	$(TEST_FILE_PIPELINE)
	$(TEST_STORAGE)
	$(TEST_SESSION)
	$(TEST_UPLOAD)
	$(TEST_DOWNLOAD)
	$(TEST_CHUNK_WIRE)
	$(TEST_CHUNK_SERVICE)
	$(TEST_CHORD)
	$(TEST_CHORD_RING)
	$(TEST_SMR)
	$(TEST_2PC)
	$(TEST_IST)
	$(TEST_LFU)
	$(TEST_NETWORK)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

# Linking
$(BIN_DIR)/superpeer: $(SUPERPEER_OBJ) $(METADATA_OBJ) $(SMR_OBJ) $(CHORD_OBJ) $(LFU_OBJ) $(SUPERPEER_MAIN_OBJ) $(OBJ_DIR)/peer/storage.o $(COMMON_OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/node: $(BIN_DIR)/superpeer | $(BIN_DIR)
	cp -f $< $@

$(BIN_DIR)/client: $(PEER_MAIN_OBJ) $(PEER_OBJS) $(COMMON_OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_node: tests/unit/common/test_node.c $(OBJ_DIR)/common/node.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) 

$(BIN_DIR)/test_config: tests/unit/common/test_config.c $(OBJ_DIR)/common/config.o $(TEST_UTILS_OBJ) | $(BIN_DIR) $(OBJ_DIR)
	$(CC) $(CFLAGS) $^ -o $@

$(BIN_DIR)/test_superpeer: tests/unit/superpeer/test_superpeer.c $(SUPERPEER_OBJ) $(METADATA_OBJ) $(SMR_OBJ) $(CHORD_OBJ) $(LFU_OBJ) $(OBJ_DIR)/peer/storage.o $(COMMON_OBJS) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_metadata: tests/unit/superpeer/test_metadata.c $(METADATA_OBJ) $(COMMON_OBJS) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_compression: tests/unit/common/test_compression.c $(OBJ_DIR)/common/compression.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_file_pipeline: tests/unit/peer/test_file_pipeline.c $(OBJ_DIR)/peer/file_pipeline.o $(OBJ_DIR)/common/node.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_storage: tests/unit/peer/test_storage.c $(OBJ_DIR)/peer/storage.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@

$(BIN_DIR)/test_session: tests/unit/peer/test_session.c $(OBJ_DIR)/peer/session.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@

$(BIN_DIR)/test_upload: tests/unit/peer/test_upload.c $(OBJ_DIR)/peer/upload.o $(OBJ_DIR)/peer/file_pipeline.o $(OBJ_DIR)/peer/storage.o $(OBJ_DIR)/common/compression.o $(OBJ_DIR)/common/node.o $(OBJ_DIR)/common/protocol.o $(OBJ_DIR)/common/network.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_download: tests/unit/peer/test_download.c $(OBJ_DIR)/peer/download.o $(OBJ_DIR)/peer/replica.o $(OBJ_DIR)/peer/upload.o $(OBJ_DIR)/peer/file_pipeline.o $(OBJ_DIR)/peer/storage.o $(OBJ_DIR)/common/compression.o $(OBJ_DIR)/common/node.o $(OBJ_DIR)/common/protocol.o $(OBJ_DIR)/common/network.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_chunk_wire: tests/unit/common/test_chunk_wire.c $(OBJ_DIR)/common/protocol.o $(OBJ_DIR)/common/network.o $(OBJ_DIR)/common/node.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_chunk_service: tests/unit/superpeer/test_chunk_service.c $(SUPERPEER_OBJ) $(METADATA_OBJ) $(SMR_OBJ) $(CHORD_OBJ) $(LFU_OBJ) $(OBJ_DIR)/peer/storage.o $(COMMON_OBJS) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_chord: tests/unit/superpeer/test_chord.c $(CHORD_OBJ) $(OBJ_DIR)/common/node.o $(OBJ_DIR)/common/protocol.o $(OBJ_DIR)/common/network.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_chord_ring: tests/unit/superpeer/test_chord_ring.c $(SUPERPEER_OBJ) $(METADATA_OBJ) $(SMR_OBJ) $(CHORD_OBJ) $(LFU_OBJ) $(OBJ_DIR)/peer/storage.o $(COMMON_OBJS) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_smr: tests/unit/superpeer/test_smr.c $(METADATA_OBJ) $(SMR_OBJ) $(COMMON_OBJS) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_2pc: tests/unit/superpeer/test_2pc.c $(METADATA_OBJ) $(SMR_OBJ) $(COMMON_OBJS) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_ist: tests/unit/superpeer/test_ist.c $(METADATA_OBJ) $(SMR_OBJ) $(COMMON_OBJS) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_network: tests/unit/common/test_network.c $(OBJ_DIR)/common/network.o $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_lfu: tests/unit/superpeer/test_lfu.c $(LFU_OBJ) $(TEST_UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

# Compile tests/foo.c into obj/tests/foo.o
$(OBJ_DIR)/tests/%.o: tests/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

# Compile src/foo.c into obj/foo.o (preserves common/ and superpeer/)
$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

-include $(wildcard $(OBJ_DIR)/common/*.d) $(wildcard $(OBJ_DIR)/superpeer/*.d) \
	$(wildcard $(OBJ_DIR)/peer/*.d) $(wildcard $(OBJ_DIR)/tests/*.d) \
	$(wildcard $(OBJ_DIR)/tests/*/*.d) $(wildcard $(OBJ_DIR)/tests/*/*/*.d)

# Remove executables and objects
clean:
	rm -rf $(OBJ_DIR) $(BIN_DIR)

.PHONY: all clean test
