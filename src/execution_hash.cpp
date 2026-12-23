#include "execution_hash.h"

#include "synctoy/execution_journal.h"

#include <algorithm>
#include <memory>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__linux__)
#include <openssl/evp.h>
#endif

namespace synctoy::detail
{
namespace
{

template<class Append>
void consume(const HashChunk& read, Append append)
{
    std::array<std::uint8_t, 64 * 1024> buffer;
    while (const auto count = read(buffer))
        append(std::span(buffer).first(count));
}

#ifdef _WIN32
struct Algorithm
{
    BCRYPT_ALG_HANDLE handle{};
    ~Algorithm() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); }
};

struct Hash
{
    BCRYPT_HASH_HANDLE handle{};
    ~Hash() { if (handle) BCryptDestroyHash(handle); }
};
#endif

} // namespace

std::array<std::uint8_t, 32> execution_sha256(const HashChunk& read)
{
    std::array<std::uint8_t, 32> digest{};
#ifdef _WIN32
    Algorithm algorithm;
    Hash hash;
    if (BCryptOpenAlgorithmProvider(&algorithm.handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0
        || BCryptCreateHash(algorithm.handle, &hash.handle, nullptr, 0, nullptr, 0, 0) < 0)
        throw ExecutionJournalError("cannot initialize execution SHA-256");
    consume(read, [&](std::span<std::uint8_t> bytes)
    {
        if (BCryptHashData(hash.handle, bytes.data(), static_cast<ULONG>(bytes.size()), 0) < 0)
            throw ExecutionJournalError("cannot hash execution data");
    });
    if (BCryptFinishHash(hash.handle, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        throw ExecutionJournalError("cannot finish execution SHA-256");
#elif defined(__linux__)
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1)
        throw ExecutionJournalError("cannot initialize execution SHA-256");
    consume(read, [&](std::span<const std::uint8_t> bytes)
    {
        if (EVP_DigestUpdate(hash.get(), bytes.data(), bytes.size()) != 1)
            throw ExecutionJournalError("cannot hash execution data");
    });
    unsigned length = 0;
    if (EVP_DigestFinal_ex(hash.get(), digest.data(), &length) != 1 || length != digest.size())
        throw ExecutionJournalError("cannot finish execution SHA-256");
#else
    (void)read;
    throw ExecutionJournalError("execution SHA-256 is unavailable on this platform");
#endif
    return digest;
}

std::array<std::uint8_t, 32> execution_sha256(std::span<const std::uint8_t> bytes)
{
    return execution_sha256([&](std::span<std::uint8_t> chunk)
    {
        const auto count = std::min(bytes.size(), chunk.size());
        std::ranges::copy(bytes.first(count), chunk.begin());
        bytes = bytes.subspan(count);
        return count;
    });
}

} // namespace synctoy::detail
