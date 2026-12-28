"""Compare Python decoding strategies selected by a GraphC source pattern.

This simulation does not time the C++ collection decoder.
"""

import sys, time, struct, re

def main():
    path = sys.argv[1]
    with open(path, 'r') as f:
        source = f.read()

    # Determine if the 8-byte fast-path optimization is present
    has_fastpath = bool(re.search(r'bytes\.size\(\)\s*==\s*8', source))

    # Representative inputs: 8-byte big-endian encoded uint64 values
    # Use values that fit in uint64 to avoid struct.error overflow
    test_values = []
    for i in range(1000):
        # Use i * 0x0101010101010101 but mask to uint64 range
        val = (i * 0x0101010101010101) & 0xFFFFFFFFFFFFFFFF
        test_values.append(val)

    # Encode as big-endian 8-byte sequences
    test_data = b''.join(struct.pack('>Q', v) for v in test_values)

    # Simulate the read operation based on which version we have
    def read_original(data):
        result = 0
        for byte in data:
            result = (result << 8) | byte
        return result

    def read_optimized(data):
        if len(data) == 8:
            return struct.unpack('>Q', data)[0]
        result = 0
        for byte in data:
            result = (result << 8) | byte
        return result

    read_func = read_optimized if has_fastpath else read_original

    # Warmup
    for i in range(100):
        read_func(test_data[i*8:(i+1)*8])

    # Benchmark
    start = time.perf_counter()
    checksum = 0
    for i in range(10000):
        chunk = test_data[(i % 1000)*8:(i % 1000)*8 + 8]
        val = read_func(chunk)
        checksum = (checksum + val) & 0xFFFFFFFFFFFFFFFF
    elapsed_ms = (time.perf_counter() - start) * 1000.0

    # Print: elapsed_ms checksum (two whitespace-separated fields)
    print(f"{elapsed_ms:.6f} {checksum}")

if __name__ == '__main__':
    main()
