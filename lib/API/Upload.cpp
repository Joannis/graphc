#include "Internal.h"

namespace graphc {
const Session::ReadyInput &Session::requireInput(const Value &value) const {
  auto digest = Digest::parse(value.string());
  if (!ready || ready->identity.at("digest").string() != digest.hex())
    throw Error("input", "digest does not identify a completed input in this session");
  return *ready;
}

Value Session::receive(const Value &args) {
  auto finish = [&](std::string bytes, std::optional<Digest> expected) -> Value {
    Input input(std::move(bytes));
    auto identity = input.identity();
    if (expected && expected->hex() != identity.at("digest").string())
      throw Error("input_digest", "input bytes differ from the expected digest");
    ready.emplace(std::move(input), identity);
    pending.reset();
    auto response = identity.object();
    response["complete"] = true;
    return response;
  };
  std::optional<Digest> expected;
  if (auto *pin = args.find("expect_digest"))
    expected = Digest::parse(pin->string());
  if (auto *output = args.find("output_digest")) {
    if (args.object().size() != 1u + expected.has_value())
      throw Error("field", "output_digest is exclusive with upload fields");
    auto digest = Digest::parse(output->string());
    if (streamOutput && streamOutput->outputDigest == digest) {
      if (streamOutput->outputBytes > MaxInputBytes)
        throw Error("limit", "stream output exceeds the single snapshot limit");
      std::string bytes;
      streamOutput->copy([&](std::string_view chunk) { bytes.append(chunk); });
      return finish(std::move(bytes), expected);
    }
    auto it = outputs.find(digest);
    if (it == outputs.end())
      throw Error("output", "digest not present in the last execution of this session");
    return finish(std::string(it->second.bytes()), expected);
  }

  auto *data = args.find("data");
  if (!data)
    throw Error("field", "expected data or output_digest");
  auto chunk = Input::parse(*data);
  size_t count = chunk.bytes().size();
  if (count > api::MaxChunkBytes)
    throw Error("limit", "input chunk exceeds 256 KiB");
  if (auto *bytes = args.find("bytes")) {
    if (args.find("offset") || args.find("upload"))
      throw Error("field", "bytes is exclusive with offset and upload");
    auto size = bytes->integer();
    if (size < 0 || static_cast<uint64_t>(size) > MaxInputBytes)
      throw Error("limit", "input size must be 0..16777216 bytes");
    size_t total = static_cast<size_t>(size);
    if (count == total)
      return finish(std::string(chunk.bytes()), expected);
    if (!count || count > total)
      throw Error("range", "first chunk must advance within the declared input size");
    pending.emplace(NodeID::random(), total, expected, std::string(chunk.bytes()));
  } else {
    if (expected || !args.find("offset") || !args.find("upload"))
      throw Error("field", "continue with upload, offset and data");
    auto handle = api::id(args, "upload");
    if (!pending || pending->handle != handle)
      throw Error("upload", "unknown or expired upload");
    auto offset = static_cast<size_t>(args.at("offset").integer());
    if (offset != pending->bytes.size())
      throw Error("offset",
                  "expected next byte offset " + std::to_string(pending->bytes.size()));
    if (!count || count > pending->size - offset)
      throw Error("range", "chunk must advance within the declared input size");
    pending->bytes.append(chunk.bytes());
    if (pending->bytes.size() == pending->size) {
      auto complete = std::move(*pending);
      pending.reset();
      return finish(std::move(complete.bytes), complete.expected);
    }
  }
  return Object{{"complete", false},
                {"upload", pending->handle.str()},
                {"bytes", pending->size},
                {"next", pending->bytes.size()}};
}
} // namespace graphc
