#pragma once

#include <uzlib.h>

#include <cstddef>

// Return value for readAtMost().
enum class InflateStatus {
  Ok,     // Output buffer full; more compressed data remains.
  Done,   // Stream ended cleanly (TINF_DONE). produced may be < maxLen.
  Error,  // Decompression failed.
};

// Streaming deflate decompressor wrapping uzlib.
//
// NOTE: retained for FontDecompressor's tiny one-shot flash-resident group
// decompressions, PDF flate streams, and dictzip. Throughput paths (zip
// entries, PNG IDAT) use InflateStream (lib/miniz).
//
// uzlib_uncomp is the first member so a callback can recover the enclosing
// object with reinterpret_cast (DictZip). The 32KB window is never on the
// stack: init(true) borrows one shared heap buffer, and initWithSegments()
// uses caller-owned 8KB blocks.
//
// Two modes:
//   init(false)  — one-shot: input is a contiguous buffer, call read() once.
//   init(true)   — streaming: borrows the shared ring buffer for back-references
//                  across multiple read() / readAtMost() calls.
//
class InflateReader {
 public:
  InflateReader() = default;
  ~InflateReader();

  InflateReader(const InflateReader&) = delete;
  InflateReader& operator=(const InflateReader&) = delete;

  // Size of the streaming ring buffer.
  static constexpr size_t RING_BYTES = 32768;

  // initWithSegments() takes the ring as RING_SEGMENTS separate blocks of
  // RING_SEGMENT_BYTES, so a streaming decode never needs one contiguous 32KB
  // block — on a fragmented heap the largest free block sits just under 32KB
  // long before total free memory runs out.
  static constexpr size_t RING_SEGMENT_BYTES = 8192;
  static constexpr size_t RING_SEGMENTS = RING_BYTES / RING_SEGMENT_BYTES;

  // Initialise decompressor. streaming=true borrows the shared ring buffer.
  // Returns false only in streaming mode if that buffer is already in use or
  // cannot be allocated.
  bool init(bool streaming = false);

  // Initialise streaming mode over caller-owned ring segments, each
  // RING_SEGMENT_BYTES. The segments must outlive the reader; deinit() does not
  // free them. Returns false if any segment is null (e.g. a forwarded failed
  // allocation), leaving the reader deinitialised.
  bool initWithSegments(uint8_t* const (&segments)[RING_SEGMENTS]);

  // Release the shared ring (only if this reader owns it) and reset state.
  void deinit();

  // Release the shared streaming buffer when no streaming reader is active.
  static void releaseSharedBuffer();
  static size_t retainedSharedBufferBytes();

  // Set the entire compressed input as a contiguous memory buffer.
  // Used in one-shot mode; not needed when a read callback is set.
  void setSource(const uint8_t* src, size_t len);

  // Set a uzlib-compatible read callback for streaming input.
  void setReadCallback(int (*cb)(uzlib_uncomp*));
  void setUserContext(void* ctx);

  // Consume the 2-byte zlib header (CMF + FLG) from the input stream.
  // Call this once before the first read() when input is zlib-wrapped.
  void skipZlibHeader();

  // Decompress exactly len bytes into dest.
  // Returns false if the stream ends before producing len bytes, or on error.
  bool read(uint8_t* dest, size_t len);

  // Decompress up to maxLen bytes into dest.
  // Sets *produced to the number of bytes written.
  // Returns Done when the stream ends cleanly, Ok when there is more to read,
  // and Error on failure.
  InflateStatus readAtMost(uint8_t* dest, size_t maxLen, size_t* produced);

  // Pointer to the underlying uzlib state. First member, so this is also the
  // address of the InflateReader.
  uzlib_uncomp* raw() { return &decomp; }

 private:
  // Must stay the first member (DictZip / tests cast uzlib_uncomp* back).
  uzlib_uncomp decomp{};
  uint8_t* ringBuffer = nullptr;
  bool usingSharedRingBuffer = false;
  bool streamingMode = false;
};
