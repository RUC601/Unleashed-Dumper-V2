using System.Buffers.Binary;
using System.Globalization;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using TACTLib;
using TACTLib.Client;
using TACTLib.Client.HandlerArgs;
using TACTLib.Core.Product.CommonV2;
using TACTLib.Core.Product.Tank;
using static TACTLib.Core.Product.Tank.ContentManifestFile;
using static TACTLib.Core.Product.Tank.ManifestCryptoHandler;
using static TACTLib.Core.Product.Tank.ResourceGraph;

namespace UnleashedAssetSync.Crypto;

public sealed class ManifestKeyEntry {
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("type")] public string Type { get; set; } = ""; // "cmf" or "trg"
    [JsonPropertyName("build_version")] public uint BuildVersion { get; set; }
    [JsonPropertyName("count_a")] public int CountA { get; set; } // CMF: m_dataCount, TRG: m_skinCount
    [JsonPropertyName("count_b")] public int CountB { get; set; } // CMF: m_entryCount, TRG: 0
    [JsonPropertyName("digest_sha1_hex")] public string DigestSha1Hex { get; set; } = "";
    [JsonPropertyName("key_hex")] public string KeyHex { get; set; } = "";
    [JsonPropertyName("iv_hex")] public string IvHex { get; set; } = "";
}

public sealed class CmfOverrideConfig {
    [JsonPropertyName("schema")] public string Schema { get; set; } = "unleashed-cmf-override/1";
    [JsonPropertyName("build_version")] public uint BuildVersion { get; set; }
    [JsonPropertyName("keytable_hex")] public string? KeytableHex { get; set; }
    [JsonPropertyName("formula_preset")] public string? FormulaPreset { get; set; } // "auto", "154905", "154504", "154088", ...
    [JsonPropertyName("manifest_keys")] public List<ManifestKeyEntry> ManifestKeys { get; set; } = [];
}

public sealed class ManifestHeaderDumpItem {
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("type")] public string Type { get; set; } = ""; // "cmf" or "trg"
    [JsonPropertyName("build_version")] public uint BuildVersion { get; set; }
    [JsonPropertyName("encrypted")] public bool Encrypted { get; set; }
    [JsonPropertyName("count_a")] public int CountA { get; set; }
    [JsonPropertyName("count_b")] public int CountB { get; set; }
    [JsonPropertyName("digest_sha1_hex")] public string DigestSha1Hex { get; set; } = "";
    [JsonPropertyName("header_hex")] public string HeaderHex { get; set; } = "";
    [JsonPropertyName("first_cipher_block_hex")] public string FirstCipherBlockHex { get; set; } = "";
}

public sealed class ManifestHeaderDump {
    [JsonPropertyName("schema")] public string Schema { get; set; } = "unleashed-manifest-headers/1";
    [JsonPropertyName("client_version")] public string ClientVersion { get; set; } = "";
    [JsonPropertyName("build_version")] public uint BuildVersion { get; set; }
    [JsonPropertyName("manifests")] public List<ManifestHeaderDumpItem> Manifests { get; set; } = [];
}

internal sealed record SolvedFormula(
    int KeyInit,
    int KeyStep,
    int IvInit,
    int IvStep,
    int IvMix,
    bool UseCountB = false,
    int IvDigestMult = 0,
    int IvDigestIdx = 0);

internal static class BlizzardFormulaSolver {
    // Blizzard's Tank CMF/TRG codegen picks from a finite family of init/step/mix primitives across builds.
    // Given the 512-byte keytable extracted from Overwatch.exe + the first encrypted bytes of root CMF / TRG:
    // - CMF: AssetPackageManifest.Entry[] starts with m_index = 1, 2, 3, 4 at offsets 0, 20, 40, 60 (AES blocks 0..3).
    //   Blocks 1..3 validate the 32-byte Key independently of IV; Block 0 validates the 16-byte IV.
    // - TRG: ResourceGraph.Package[] (30 bytes each) starts with m_assetGUID (0x02500000_XXXXXXXX) at offsets 0, 30, 60.
    //   Packages 1..2 (offsets 30..89, AES blocks 1..5) validate the 32-byte Key independently of IV (testing both
    //   m_skinCount and m_packageCount); Package 0 (offset 0..15, AES block 0) validates the 16-byte IV.
    private const int KeyInitCount = 5;
    private const int KeyStepCount = 7;
    private const int IvBaseInitCount = 6;
    private const int IvDigestSubInitId = 6; // kt[SignedMod(mult * digest[dIdx] - length, 512)]
    private const int IvDigestAddInitId = 7; // kt[SignedMod(mult * digest[dIdx] + length, 512)]
    private const int IvStepCount = 7;
    private const int IvMixCount = 8;

    public static byte[] ComputeKey(byte[] kt, uint buildVersion, int countA, int length, int initId, int stepId) {
        var buffer = new byte[length];
        uint okidx = initId switch {
            0 => kt[buildVersion & 511],
            1 => kt[countA & 511],
            2 => kt[(length + 256) & 511],
            3 => unchecked((uint)(length * buildVersion)),
            4 => unchecked((uint)(length * countA)),
            _ => kt[buildVersion & 511],
        };
        uint kidx = okidx;
        for (uint i = 0; i < (uint)length; ++i) {
            buffer[i] = kt[SignedMod(kidx, 512)];
            kidx = stepId switch {
                0 => unchecked(kidx - (buildVersion & 511)),
                1 => unchecked(buildVersion - kidx),
                2 => unchecked(kidx + 3),
                3 => unchecked(kidx + (uint)((buildVersion * (ulong)(uint)countA) % 7)),
                4 => unchecked(kidx + (okidx % 61)),
                5 => unchecked(kidx + (buildVersion & 511)),
                6 => unchecked(kidx + (uint)countA),
                _ => unchecked(kidx + 3),
            };
        }
        return buffer;
    }

    public static byte[] ComputeIv(
        byte[] kt,
        uint buildVersion,
        int countA,
        byte[] digest,
        int length,
        int initId,
        int stepId,
        int mixId,
        int digestMult = 0,
        int digestIdx = 0) {
        var buffer = new byte[length];
        uint okidx = initId switch {
            0 => kt[countA & 511],
            1 => kt[buildVersion & 511],
            2 => unchecked((uint)(length * buildVersion)),
            3 => kt[(digest[7] * kt[0]) & 511],
            4 => unchecked((uint)(digest[7] + countA) & 511),
            5 => kt[(length + 256) & 511],
            IvDigestSubInitId => kt[SignedMod(unchecked((uint)(digestMult * digest[digestIdx] - length)), 512)],
            IvDigestAddInitId => kt[SignedMod(unchecked((uint)(digestMult * digest[digestIdx] + length)), 512)],
            _ => kt[countA & 511],
        };
        uint kidx = okidx;
        for (int i = 0; i < length; ++i) {
            buffer[i] = kt[SignedMod(kidx, 512)];
            kidx = stepId switch {
                0 => unchecked(buildVersion - kidx),
                1 => unchecked(kidx + 3),
                2 => unchecked(kidx + (uint)countA + digest[SignedMod(countA, SHA1_DIGESTSIZE)]),
                3 => unchecked(kidx + ((uint)countA + digest[SignedMod(countA, SHA1_DIGESTSIZE)]) % 17),
                4 => unchecked(kidx + (uint)((buildVersion * (ulong)(uint)countA) % 7)),
                5 => unchecked(kidx - (buildVersion & 511)),
                6 => unchecked(kidx + (okidx % 61)),
                _ => unchecked(kidx + 3),
            };
            switch (mixId) {
                case 0: buffer[i] ^= digest[SignedMod(kidx + i, SHA1_DIGESTSIZE)]; break;
                case 1: buffer[i] ^= digest[SignedMod(kidx - i, SHA1_DIGESTSIZE)]; break;
                case 2: buffer[i] ^= digest[SignedMod(kidx - 73, SHA1_DIGESTSIZE)]; break;
                case 3: buffer[i] ^= digest[SignedMod(buildVersion + i, SHA1_DIGESTSIZE)]; break;
                case 4: buffer[i] = digest[SignedMod(kidx, SHA1_DIGESTSIZE)]; break;
                case 5: buffer[i] ^= digest[SignedMod(kidx, SHA1_DIGESTSIZE)]; break;
                case 6: buffer[i] ^= digest[SignedMod(kidx + buildVersion, SHA1_DIGESTSIZE)]; break;
                case 7: buffer[i] ^= digest[SignedMod(kidx + (uint)countA, SHA1_DIGESTSIZE)]; break;
            }
        }
        return buffer;
    }

    private static IEnumerable<(int InitId, int Mult, int Idx)> EnumerateIvInits() {
        for (int ii = 0; ii < IvBaseInitCount; ++ii) yield return (ii, 0, 0);
        for (int mult = 1; mult <= 3; ++mult) {
            for (int dIdx = 0; dIdx < SHA1_DIGESTSIZE; ++dIdx) {
                yield return (IvDigestSubInitId, mult, dIdx);
            }
        }
        for (int mult = 1; mult <= 3; ++mult) {
            for (int dIdx = 0; dIdx < SHA1_DIGESTSIZE; ++dIdx) {
                yield return (IvDigestAddInitId, mult, dIdx);
            }
        }
    }

    public static SolvedFormula? TrySolveFromRootCmf(byte[] kt, ManifestHeaderDumpItem rootCmf) {
        if (kt.Length != 512 || !rootCmf.Encrypted || rootCmf.CountB < 4) return null;
        var cipher = Convert.FromHexString(rootCmf.FirstCipherBlockHex);
        if (cipher.Length < 64) return null; // need 4 AES blocks (64 bytes) to cover Entry 0, 1, 2, 3
        var digest = Convert.FromHexString(rootCmf.DigestSha1Hex);
        if (digest.Length != 20) return null;

        // Step 1: Solve Key using AES blocks 1..3 (independent of IV!)
        // Entry 1 m_index == 2 at offset 20 (block 1 bytes 4..7)
        // Entry 2 m_index == 3 at offset 40 (block 2 bytes 8..11)
        // Entry 3 m_index == 4 at offset 60 (block 3 bytes 12..15)
        int solvedKeyInit = -1, solvedKeyStep = -1;
        byte[]? solvedKey = null;
        var zeroIv = new byte[16];
        var plain = new byte[64];

        for (int ki = 0; ki < KeyInitCount && solvedKey == null; ++ki) {
            for (int ks = 0; ks < KeyStepCount && solvedKey == null; ++ks) {
                var key = ComputeKey(kt, rootCmf.BuildVersion, rootCmf.CountA, 32, ki, ks);
                using var aes = Aes.Create();
                aes.Key = key;
                aes.IV = zeroIv;
                aes.Mode = CipherMode.CBC;
                aes.Padding = PaddingMode.None;
                using var dec = aes.CreateDecryptor();
                dec.TransformBlock(cipher, 0, 64, plain, 0);

                uint idx1 = BinaryPrimitives.ReadUInt32LittleEndian(plain.AsSpan(20, 4));
                uint idx2 = BinaryPrimitives.ReadUInt32LittleEndian(plain.AsSpan(40, 4));
                uint idx3 = BinaryPrimitives.ReadUInt32LittleEndian(plain.AsSpan(60, 4));
                if (idx1 == 2 && idx2 == 3 && idx3 == 4) {
                    solvedKeyInit = ki;
                    solvedKeyStep = ks;
                    solvedKey = key;
                }
            }
        }

        if (solvedKey == null) return null;

        // Step 2: Solve IV using AES block 0 (Entry 0 m_index == 1 at offset 0)
        // Also check bytes 4..11 for reasonable entry metadata to eliminate 1-in-2^32 false positives.
        var rawBlock0 = new byte[16];
        using (var aes = Aes.Create()) {
            aes.Key = solvedKey;
            aes.IV = zeroIv;
            aes.Mode = CipherMode.CBC;
            aes.Padding = PaddingMode.None;
            using var dec = aes.CreateDecryptor();
            dec.TransformBlock(cipher, 0, 16, rawBlock0, 0);
        }

        SolvedFormula? firstMatch = null;
        foreach (var (ii, mult, dIdx) in EnumerateIvInits()) {
            for (int ist = 0; ist < IvStepCount; ++ist) {
                for (int im = 0; im < IvMixCount; ++im) {
                    var iv = ComputeIv(kt, rootCmf.BuildVersion, rootCmf.CountA, digest, 16, ii, ist, im, mult, dIdx);
                    uint idx0 =
                        (uint)(rawBlock0[0] ^ iv[0]) |
                        ((uint)(rawBlock0[1] ^ iv[1]) << 8) |
                        ((uint)(rawBlock0[2] ^ iv[2]) << 16) |
                        ((uint)(rawBlock0[3] ^ iv[3]) << 24);
                    if (idx0 == 1) {
                        var candidate = new SolvedFormula(solvedKeyInit, solvedKeyStep, ii, ist, im, false, mult, dIdx);
                        // Prefer match where Entry[0] second dword looks valid (e.g. hash/size != garbage) or return first
                        uint d2 =
                            (uint)(rawBlock0[8] ^ iv[8]) |
                            ((uint)(rawBlock0[9] ^ iv[9]) << 8) |
                            ((uint)(rawBlock0[10] ^ iv[10]) << 16) |
                            ((uint)(rawBlock0[11] ^ iv[11]) << 24);
                        if (d2 == 0) return candidate;
                        firstMatch ??= candidate;
                    }
                }
            }
        }

        if (firstMatch != null) return firstMatch;

        // Even if IV formula was novel, Key is solved (TACTLib tolerates Entry[0] IV mismatch with warning)
        return new SolvedFormula(solvedKeyInit, solvedKeyStep, 0, 0, 0);
    }

    public static SolvedFormula? TrySolveFromTrg(byte[] kt, ManifestHeaderDumpItem trg, SolvedFormula? cmfHint) {
        if (kt.Length != 512 || !trg.Encrypted) return null;
        var cipher = Convert.FromHexString(trg.FirstCipherBlockHex);
        if (cipher.Length < 96) return null; // need 6 AES blocks (96 bytes) to cover Package[0..2] (30B each)
        var digest = Convert.FromHexString(trg.DigestSha1Hex);
        if (digest.Length != 20) return null;

        int solvedKeyInit = -1, solvedKeyStep = -1;
        bool solvedUseCountB = false;
        byte[]? solvedKey = null;
        var zeroIv = new byte[16];
        var plain = new byte[96];

        static bool LooksLikePackageGuid(ulong guid) => (guid >> 32) == 0x02500000UL && (guid & 0xFFFFFFFFUL) != 0;

        // Try both CountA (m_skinCount) and CountB (m_packageCount)
        var countChoices = new List<(bool useCountB, int count)> { (false, trg.CountA) };
        if (trg.CountB > 0 && trg.CountB != trg.CountA) {
            countChoices.Add((true, trg.CountB));
        }

        foreach (var (useCountB, countVal) in countChoices) {
            for (int ki = 0; ki < KeyInitCount && solvedKey == null; ++ki) {
                for (int ks = 0; ks < KeyStepCount && solvedKey == null; ++ks) {
                    var key = ComputeKey(kt, trg.BuildVersion, countVal, 32, ki, ks);
                    using var aes = Aes.Create();
                    aes.Key = key;
                    aes.IV = zeroIv;
                    aes.Mode = CipherMode.CBC;
                    aes.Padding = PaddingMode.None;
                    using var dec = aes.CreateDecryptor();
                    dec.TransformBlock(cipher, 0, 96, plain, 0);

                    // Package[1] starts at offset 30, Package[2] starts at offset 60 (both fully in blocks 1..5, IV-independent)
                    ulong guid1 = BinaryPrimitives.ReadUInt64LittleEndian(plain.AsSpan(30, 8));
                    ulong guid2 = BinaryPrimitives.ReadUInt64LittleEndian(plain.AsSpan(60, 8));
                    if (LooksLikePackageGuid(guid1) && LooksLikePackageGuid(guid2)) {
                        solvedKeyInit = ki;
                        solvedKeyStep = ks;
                        solvedUseCountB = useCountB;
                        solvedKey = key;
                    }
                }
            }
            if (solvedKey != null) break;
        }

        if (solvedKey == null) return null;

        int ivCountVal = solvedUseCountB ? trg.CountB : trg.CountA;
        var rawBlock0 = new byte[16];
        using (var aes = Aes.Create()) {
            aes.Key = solvedKey;
            aes.IV = zeroIv;
            aes.Mode = CipherMode.CBC;
            aes.Padding = PaddingMode.None;
            using var dec = aes.CreateDecryptor();
            dec.TransformBlock(cipher, 0, 16, rawBlock0, 0);
        }

        // First check if CMF's IV step/mix matches (common case: same step & mix, possibly different digest init)
        SolvedFormula? weakMatch = null;
        var stepOrder = cmfHint != null
            ? Enumerable.Repeat(cmfHint.IvStep, 1).Concat(Enumerable.Range(0, IvStepCount).Where(x => x != cmfHint.IvStep))
            : Enumerable.Range(0, IvStepCount);
        var mixOrder = cmfHint != null
            ? Enumerable.Repeat(cmfHint.IvMix, 1).Concat(Enumerable.Range(0, IvMixCount).Where(x => x != cmfHint.IvMix))
            : Enumerable.Range(0, IvMixCount);

        Span<byte> b0 = stackalloc byte[16];
        foreach (int ist in stepOrder) {
            foreach (int im in mixOrder) {
                foreach (var (ii, mult, dIdx) in EnumerateIvInits()) {
                    var iv = ComputeIv(kt, trg.BuildVersion, ivCountVal, digest, 16, ii, ist, im, mult, dIdx);
                    for (int k = 0; k < 16; ++k) b0[k] = (byte)(rawBlock0[k] ^ iv[k]);
                    ulong guid0 = BinaryPrimitives.ReadUInt64LittleEndian(b0[..8]);
                    ulong keyId0 = BinaryPrimitives.ReadUInt64LittleEndian(b0[8..16]);
                    if (LooksLikePackageGuid(guid0)) {
                        var candidate = new SolvedFormula(solvedKeyInit, solvedKeyStep, ii, ist, im, solvedUseCountB, mult, dIdx);
                        if (keyId0 == 0) return candidate; // 96-bit exact match
                        weakMatch ??= candidate;
                    }
                }
            }
        }

        return weakMatch ?? new SolvedFormula(solvedKeyInit, solvedKeyStep, 0, 0, 0, solvedUseCountB);
    }

    public static (SolvedFormula Cmf, SolvedFormula Trg) PresetToFormulas(string preset) => preset switch {
        "155905" => (
            new SolvedFormula(0, 6, IvDigestSubInitId, 5, 6, false, 2, 13),
            new SolvedFormula(0, 6, IvDigestSubInitId, 5, 6, true, 3, 11)),
        "154504" => (new SolvedFormula(2, 2, 2, 2, 3), new SolvedFormula(2, 2, 2, 2, 3)),
        "154088" => (new SolvedFormula(3, 3, 3, 1, 1), new SolvedFormula(3, 3, 3, 1, 1)),
        "153619" => (new SolvedFormula(2, 3, 3, 4, 2), new SolvedFormula(2, 3, 3, 4, 2)),
        "153264" => (new SolvedFormula(2, 4, 4, 3, 4), new SolvedFormula(2, 4, 4, 3, 4)),
        "152736" => (new SolvedFormula(1, 1, 1, 3, 4), new SolvedFormula(1, 1, 1, 3, 4)),
        "154905" or _ => (new SolvedFormula(0, 0, 0, 0, 0), new SolvedFormula(0, 0, 0, 0, 0)),
    };
}

internal sealed class ExternalCmfProvider : ICMFEncryptionProc {
    private readonly byte[]? _keytable;
    private readonly SolvedFormula _formula;
    private readonly Dictionary<string, byte[]> _ivByDigest = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<(uint, int, int), byte[]> _keyByHeader = new();
    private readonly byte[]? _fallbackKey;

    public ExternalCmfProvider(CmfOverrideConfig cfg, SolvedFormula formula) {
        _formula = formula;
        if (!string.IsNullOrWhiteSpace(cfg.KeytableHex)) {
            _keytable = ExternalCryptoRegistry.DecodeKeytableHex(cfg.KeytableHex);
        }
        if (cfg.ManifestKeys != null) {
            foreach (var entry in cfg.ManifestKeys) {
                if (entry == null || !string.Equals(entry.Type, "cmf", StringComparison.OrdinalIgnoreCase)) continue;
                if (!string.IsNullOrWhiteSpace(entry.KeyHex)) {
                    var key = ExternalCryptoRegistry.DecodeHexField(entry.KeyHex, "manifest_keys[].key_hex");
                    _keyByHeader[(entry.BuildVersion, entry.CountA, entry.CountB)] = key;
                    _fallbackKey ??= key;
                }
                if (!string.IsNullOrWhiteSpace(entry.IvHex) && !string.IsNullOrWhiteSpace(entry.DigestSha1Hex)) {
                    _ivByDigest[entry.DigestSha1Hex.Trim()] = ExternalCryptoRegistry.DecodeHexField(entry.IvHex, "manifest_keys[].iv_hex");
                }
            }
        }
    }

    public byte[] Key(CMFHeader header, int length) {
        if (_keyByHeader.TryGetValue((header.m_buildVersion, header.m_dataCount, header.m_entryCount), out var exact)) {
            if (exact.Length < length) throw new InvalidDataException($"CMF override key too short ({exact.Length} < {length})");
            return exact[..length];
        }
        if (_fallbackKey != null && _keytable == null) {
            if (_fallbackKey.Length < length) throw new InvalidDataException($"CMF fallback key too short ({_fallbackKey.Length} < {length})");
            return _fallbackKey[..length];
        }
        if (_keytable is { Length: 512 }) {
            return BlizzardFormulaSolver.ComputeKey(_keytable, header.m_buildVersion, header.m_dataCount, length, _formula.KeyInit, _formula.KeyStep);
        }
        throw new InvalidOperationException($"No CMF key override available for build {header.m_buildVersion}");
    }

    public byte[] IV(CMFHeader header, byte[] digest, int length) {
        var digestHex = Convert.ToHexString(digest);
        if (_ivByDigest.TryGetValue(digestHex, out var exact)) {
            if (exact.Length < length) throw new InvalidDataException($"CMF override IV too short ({exact.Length} < {length})");
            return exact[..length];
        }
        if (_keytable is { Length: 512 }) {
            return BlizzardFormulaSolver.ComputeIv(
                _keytable, header.m_buildVersion, header.m_dataCount, digest, length,
                _formula.IvInit, _formula.IvStep, _formula.IvMix, _formula.IvDigestMult, _formula.IvDigestIdx);
        }
        throw new InvalidOperationException($"No CMF IV override available for build {header.m_buildVersion} digest={digestHex}");
    }
}

internal sealed class ExternalTrgProvider : ITRGEncryptionProc {
    private readonly byte[]? _keytable;
    private readonly SolvedFormula _formula;
    private readonly Dictionary<string, byte[]> _ivByDigest = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<(uint, int), byte[]> _keyByHeader = new();
    private readonly byte[]? _fallbackKey;

    public ExternalTrgProvider(CmfOverrideConfig cfg, SolvedFormula formula) {
        _formula = formula;
        if (!string.IsNullOrWhiteSpace(cfg.KeytableHex)) {
            _keytable = ExternalCryptoRegistry.DecodeKeytableHex(cfg.KeytableHex);
        }
        if (cfg.ManifestKeys != null) {
            foreach (var entry in cfg.ManifestKeys) {
                if (entry == null || !string.Equals(entry.Type, "trg", StringComparison.OrdinalIgnoreCase)) continue;
                if (!string.IsNullOrWhiteSpace(entry.KeyHex)) {
                    var key = ExternalCryptoRegistry.DecodeHexField(entry.KeyHex, "manifest_keys[].key_hex");
                    _keyByHeader[(entry.BuildVersion, entry.CountA)] = key;
                    _fallbackKey ??= key;
                }
                if (!string.IsNullOrWhiteSpace(entry.IvHex) && !string.IsNullOrWhiteSpace(entry.DigestSha1Hex)) {
                    _ivByDigest[entry.DigestSha1Hex.Trim()] = ExternalCryptoRegistry.DecodeHexField(entry.IvHex, "manifest_keys[].iv_hex");
                }
            }
        }
    }

    public byte[] Key(TRGHeader header, int length) {
        if (_keyByHeader.TryGetValue((header.m_buildVersion, header.m_skinCount), out var exact)) {
            if (exact.Length < length) throw new InvalidDataException($"TRG override key too short ({exact.Length} < {length})");
            return exact[..length];
        }
        if (_fallbackKey != null && _keytable == null) {
            if (_fallbackKey.Length < length) throw new InvalidDataException($"TRG fallback key too short ({_fallbackKey.Length} < {length})");
            return _fallbackKey[..length];
        }
        if (_keytable is { Length: 512 }) {
            int countVal = _formula.UseCountB ? header.m_packageCount : header.m_skinCount;
            return BlizzardFormulaSolver.ComputeKey(_keytable, header.m_buildVersion, countVal, length, _formula.KeyInit, _formula.KeyStep);
        }
        throw new InvalidOperationException($"No TRG key override available for build {header.m_buildVersion}");
    }

    public byte[] IV(TRGHeader header, byte[] digest, int length) {
        var digestHex = Convert.ToHexString(digest);
        if (_ivByDigest.TryGetValue(digestHex, out var exact)) {
            if (exact.Length < length) throw new InvalidDataException($"TRG override IV too short ({exact.Length} < {length})");
            return exact[..length];
        }
        if (_keytable is { Length: 512 }) {
            int countVal = _formula.UseCountB ? header.m_packageCount : header.m_skinCount;
            return BlizzardFormulaSolver.ComputeIv(
                _keytable, header.m_buildVersion, countVal, digest, length,
                _formula.IvInit, _formula.IvStep, _formula.IvMix, _formula.IvDigestMult, _formula.IvDigestIdx);
        }
        throw new InvalidOperationException($"No TRG IV override available for build {header.m_buildVersion} digest={digestHex}");
    }
}

public static class ExternalCryptoRegistry {
    public static void EnsureBaseProvidersInitialized() {
        var handlerType = typeof(ManifestCryptoHandler);
        var flagField = handlerType.GetField("_baseProvidersFound", BindingFlags.NonPublic | BindingFlags.Static);
        var findMethod = handlerType.GetMethod("FindProviders", BindingFlags.NonPublic | BindingFlags.Static);
        if (flagField != null && findMethod != null && !(bool)(flagField.GetValue(null) ?? false)) {
            findMethod.Invoke(null, null);
            flagField.SetValue(null, true);
        }
    }

    internal static byte[] DecodeHexField(string hex, string fieldName) {
        try {
            return Convert.FromHexString(hex.Trim());
        } catch (FormatException ex) {
            throw new InvalidDataException($"Invalid hex in cmf_override.json field '{fieldName}': {ex.Message}", ex);
        }
    }

    internal static byte[] DecodeKeytableHex(string hex) {
        var bytes = DecodeHexField(hex, "keytable_hex");
        if (bytes.Length != 512) {
            throw new InvalidDataException($"cmf_override.json keytable_hex must decode to 512 bytes (got {bytes.Length})");
        }
        return bytes;
    }

    public static bool HasBuiltInProvider(uint buildVersion) {
        EnsureBaseProvidersInitialized();
        var cmfMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ICMFEncryptionProc));
        var trgMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ITRGEncryptionProc));
        return cmfMap.TryGetValue(buildVersion, out var cmf) && cmf is not ExternalCmfProvider
            && trgMap.TryGetValue(buildVersion, out var trg) && trg is not ExternalTrgProvider;
    }

    public static bool IsExternalOverrideActive(uint buildVersion) {
        EnsureBaseProvidersInitialized();
        var cmfMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ICMFEncryptionProc));
        var trgMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ITRGEncryptionProc));
        return (cmfMap.TryGetValue(buildVersion, out var cmf) && cmf is ExternalCmfProvider)
            || (trgMap.TryGetValue(buildVersion, out var trg) && trg is ExternalTrgProvider);
    }

    public static CmfOverrideConfig? ApplyCmfOverride(
        string? overridePath,
        bool forceOverride,
        string? owDir = null,
        ClientHandler? client = null,
        string textLang = "enUS",
        string speechLang = "enUS",
        string? region = null,
        string? extraKeyringPath = null) {
        if (string.IsNullOrWhiteSpace(overridePath)) {
            return null;
        }
        if (!File.Exists(overridePath)) {
            throw new FileNotFoundException($"CMF override file not found: {overridePath}", overridePath);
        }
        var json = File.ReadAllText(overridePath);
        var cfg = JsonSerializer.Deserialize<CmfOverrideConfig>(json)
                  ?? throw new InvalidDataException($"Invalid cmf_override JSON: {overridePath}");

        bool hasKeytable = !string.IsNullOrWhiteSpace(cfg.KeytableHex);
        bool hasManifestKey = cfg.ManifestKeys != null && cfg.ManifestKeys.Any(e => e != null && !string.IsNullOrWhiteSpace(e.KeyHex));
        if (!hasKeytable && !hasManifestKey) {
            throw new InvalidDataException($"cmf_override.json provides neither keytable_hex nor manifest_keys: {overridePath}");
        }

        uint targetBuild = cfg.BuildVersion;
        ManifestHeaderDump? probedHeaders = null;
        if (client != null) {
            try {
                probedHeaders = DumpManifestHeaders(client, textLang, speechLang, region);
                if (targetBuild == 0) targetBuild = probedHeaders.BuildVersion;
            } catch {
                // fallback to preset if header dump fails
            }
        } else if (!string.IsNullOrWhiteSpace(owDir)) {
            try {
                probedHeaders = DumpManifestHeaders(owDir, textLang, speechLang, region, extraKeyringPath);
                if (targetBuild == 0) targetBuild = probedHeaders.BuildVersion;
            } catch {
                // fallback to preset if header dump fails
            }
        }
        if (targetBuild == 0) {
            throw new InvalidDataException("cmf_override.json missing non-zero build_version (and could not detect from CASC)");
        }
        cfg.BuildVersion = targetBuild;

        string preset = string.IsNullOrWhiteSpace(cfg.FormulaPreset) ? "auto" : cfg.FormulaPreset.Trim();
        var (cmfFormula, trgFormula) = BlizzardFormulaSolver.PresetToFormulas(preset);
        bool isAuto = string.Equals(preset, "auto", StringComparison.OrdinalIgnoreCase);

        EnsureBaseProvidersInitialized();
        var cmfMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ICMFEncryptionProc));
        var trgMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ITRGEncryptionProc));

        var targetBuilds = new HashSet<uint> { cfg.BuildVersion };
        if (probedHeaders != null && probedHeaders.BuildVersion != 0) {
            targetBuilds.Add(probedHeaders.BuildVersion);
        }
        bool needsExternalOverride = forceOverride || targetBuilds.Any(b =>
            !cmfMap.ContainsKey(b) || cmfMap[b] is ExternalCmfProvider ||
            !trgMap.ContainsKey(b) || trgMap[b] is ExternalTrgProvider);

        if (isAuto && hasKeytable && probedHeaders != null && needsExternalOverride) {
            var kt = DecodeKeytableHex(cfg.KeytableHex!);
            var rootCmf = PickRootCmfForSolver(probedHeaders.Manifests);
            SolvedFormula? solvedCmf = rootCmf != null ? BlizzardFormulaSolver.TrySolveFromRootCmf(kt, rootCmf) : null;
            var rootTrg = probedHeaders.Manifests.FirstOrDefault(m => m.Type == "trg" && m.Encrypted);
            SolvedFormula? solvedTrg = rootTrg != null ? BlizzardFormulaSolver.TrySolveFromTrg(kt, rootTrg, solvedCmf) : null;

            if (solvedCmf != null) {
                cmfFormula = solvedCmf;
                trgFormula = solvedTrg ?? solvedCmf;
            } else if (!hasManifestKey && rootCmf != null) {
                throw new InvalidDataException(
                    $"CMF auto-solver could not match key/IV formula for build {targetBuild} using {Path.GetFileName(overridePath)}. " +
                    "This build may use a new Blizzard CMF/TRG formula; update BlizzardFormulaSolver or add ProCMF/ProTRG providers.");
            }
        }

        var cmfProvider = new ExternalCmfProvider(cfg, cmfFormula);
        var trgProvider = new ExternalTrgProvider(cfg, trgFormula);

        foreach (uint b in targetBuilds) {
            if (forceOverride || !cmfMap.ContainsKey(b) || cmfMap[b] is ExternalCmfProvider) {
                AddProvider(TACTProduct.Overwatch, typeof(ICMFEncryptionProc), cmfProvider, b);
            }
            if (forceOverride || !trgMap.ContainsKey(b) || trgMap[b] is ExternalTrgProvider) {
                AddProvider(TACTProduct.Overwatch, typeof(ITRGEncryptionProc), trgProvider, b);
            }
        }
        return cfg;
    }

    private static ManifestHeaderDumpItem? PickRootCmfForSolver(List<ManifestHeaderDumpItem> manifests) {
        ManifestHeaderDumpItem? fallback = null;
        foreach (var m in manifests) {
            if (m.Type != "cmf" || !m.Encrypted || m.CountB < 4) continue;
            fallback ??= m;
            var stem = Path.GetFileNameWithoutExtension(m.Name);
            bool isSpeech = stem.Contains(ProductHandler_Tank.SPEECH_MANIFEST_NAME, StringComparison.OrdinalIgnoreCase);
            bool isText = stem.Contains(ProductHandler_Tank.TEXT_MANIFEST_NAME, StringComparison.OrdinalIgnoreCase);
            if (!isSpeech && !isText && ProductHandler_Tank.GetManifestLocale(stem) == null) {
                return m;
            }
        }
        return fallback;
    }

    public static int LoadExtraKeyring(ClientHandler client, string? extraKeyringPath) {
        if (string.IsNullOrWhiteSpace(extraKeyringPath)) {
            return 0;
        }
        if (!File.Exists(extraKeyringPath)) {
            throw new FileNotFoundException($"Extra keyring file not found: {extraKeyringPath}", extraKeyringPath);
        }
        var keyring = client.ConfigHandler?.Keyring;
        if (keyring == null) return 0;

        int loaded = 0;
        int lineNo = 0;
        foreach (var rawLine in File.ReadLines(extraKeyringPath)) {
            lineNo++;
            var line = rawLine.Split('#')[0].Trim();
            if (string.IsNullOrWhiteSpace(line)) continue;
            var parts = line.Split([' ', '\t'], StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 2) {
                throw new InvalidDataException($"Invalid keyring entry at line {lineNo} in '{extraKeyringPath}': expected '<key_id_hex> <key_hex> [0|1]'");
            }
            bool enabled = true;
            if (parts.Length >= 3) {
                if (parts[2] == "0") enabled = false;
                else if (parts[2] == "1") enabled = true;
                else throw new InvalidDataException($"Invalid keyring enabled flag '{parts[2]}' at line {lineNo} in '{extraKeyringPath}' (expected 0 or 1)");
            }
            if (!ulong.TryParse(parts[0], NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var keyId) || keyId == 0) {
                throw new InvalidDataException($"Invalid keyring key ID '{parts[0]}' at line {lineNo} in '{extraKeyringPath}'");
            }
            byte[] keyBytes;
            try {
                keyBytes = Convert.FromHexString(parts[1]);
            } catch (FormatException ex) {
                throw new InvalidDataException($"Invalid keyring hex key at line {lineNo} in '{extraKeyringPath}': {ex.Message}", ex);
            }
            if (keyBytes.Length != 16 && keyBytes.Length != 32) {
                throw new InvalidDataException($"Invalid keyring key length ({keyBytes.Length} bytes) at line {lineNo} in '{extraKeyringPath}': expected 16 or 32 bytes");
            }
            if (!enabled) continue;
            keyring.AddKey(keyId, keyBytes);
            keyring.AddKey(BinaryPrimitives.ReverseEndianness(keyId), keyBytes);
            loaded++;
        }
        return loaded;
    }

    public static ManifestHeaderDump DumpManifestHeaders(
        string owDir,
        string textLang = "enUS",
        string speechLang = "enUS",
        string? region = null,
        string? extraKeyringPath = null) {
        var detectedRegion = region ?? DetectManifestRegion(owDir);
        var args = new ClientCreateArgs {
            TextLanguage = textLang,
            SpeechLanguage = speechLang,
            Online = false,
            LoadRoot = false,
            LoadVFS = false,
            HandlerArgs = new ClientCreateArgs_Tank {
                ManifestRegion = detectedRegion,
                LoadManifest = false,
            },
        };
        var client = new ClientHandler(owDir, args);
        if (client.Product != TACTProduct.Overwatch) {
            throw new InvalidOperationException($"Not an Overwatch installation: {owDir} (product={client.Product})");
        }
        LoadExtraKeyring(client, extraKeyringPath);
        return DumpManifestHeaders(client, textLang, speechLang, detectedRegion);
    }

    public static ManifestHeaderDump DumpManifestHeaders(
        ClientHandler client,
        string textLang = "enUS",
        string speechLang = "enUS",
        string? region = null) {
        if (client.Product != TACTProduct.Overwatch) {
            throw new InvalidOperationException($"Not an Overwatch installation (product={client.Product})");
        }
        var detectedRegion = region
            ?? (client.CreateArgs.HandlerArgs as ClientCreateArgs_Tank)?.ManifestRegion
            ?? DetectManifestRegion(client.BasePath);

        using var rootStream = client.OpenCKey(client.ConfigHandler.BuildConfig.Root.ContentKey)
            ?? throw new InvalidOperationException("Cannot open Overwatch root manifest from CASC");
        List<RootFile> rootFiles;
        using (var reader = new StreamReader(rootStream)) {
            rootFiles = RootFile.ParseList(reader);
        }

        client.InstallationInfo.Values.TryGetValue("Version", out var clientVersion);
        var dump = new ManifestHeaderDump {
            ClientVersion = clientVersion ?? "",
        };

        foreach (var rf in rootFiles) {
            if (string.IsNullOrWhiteSpace(rf.FileName)) continue;
            var ext = Path.GetExtension(rf.FileName).ToLowerInvariant();
            if (ext != ".cmf" && ext != ".trg") continue;

            var fileName = Path.GetFileName(rf.FileName);
            var stem = Path.GetFileNameWithoutExtension(rf.FileName);
            if (!fileName.StartsWith("Win_", StringComparison.OrdinalIgnoreCase)) continue;
            if (!fileName.Contains($"R{detectedRegion}", StringComparison.OrdinalIgnoreCase)) continue;

            var locale = ProductHandler_Tank.GetManifestLocale(stem);
            if (ext == ".cmf") {
                bool isSpeech = stem.Contains(ProductHandler_Tank.SPEECH_MANIFEST_NAME);
                if (isSpeech && locale != speechLang) continue;
                if (!isSpeech && locale != null && locale != textLang) continue;
            }

            using var stream = client.OpenCKey(rf.MD5);
            if (stream == null) continue;
            using var ms = new MemoryStream();
            stream.CopyTo(ms);
            var bytes = ms.ToArray();
            var digest = SHA1.HashData(Encoding.ASCII.GetBytes(fileName));

            if (ext == ".cmf" && bytes.Length >= 48) {
                uint buildVer = BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(0, 4));
                int dataCount = BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(32, 4));
                int entryCount = BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(40, 4));
                uint magic = BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(44, 4));
                bool encrypted = (magic >> 8) == ContentManifestFile.ENCRYPTED_MAGIC;
                if (dump.BuildVersion == 0) dump.BuildVersion = buildVer;
                int cipherLen = Math.Min(128, Math.Max(0, bytes.Length - 48));
                dump.Manifests.Add(new ManifestHeaderDumpItem {
                    Name = fileName,
                    Type = "cmf",
                    BuildVersion = buildVer,
                    Encrypted = encrypted,
                    CountA = dataCount,
                    CountB = entryCount,
                    DigestSha1Hex = Convert.ToHexString(digest),
                    HeaderHex = Convert.ToHexString(bytes.AsSpan(0, 48)),
                    FirstCipherBlockHex = cipherLen > 0 ? Convert.ToHexString(bytes.AsSpan(48, cipherLen)) : "",
                });
            } else if (ext == ".trg" && bytes.Length >= 32) {
                var hdrSize = System.Runtime.InteropServices.Marshal.SizeOf<TRGHeader>();
                if (bytes.Length >= hdrSize) {
                    var span = bytes.AsSpan(0, hdrSize);
                    var trgHdr = System.Runtime.InteropServices.MemoryMarshal.Read<TRGHeader>(span);
                    if (dump.BuildVersion == 0) dump.BuildVersion = trgHdr.m_buildVersion;
                    int cipherLen = Math.Min(128, Math.Max(0, bytes.Length - hdrSize));
                    dump.Manifests.Add(new ManifestHeaderDumpItem {
                        Name = fileName,
                        Type = "trg",
                        BuildVersion = trgHdr.m_buildVersion,
                        Encrypted = trgHdr.IsEncrypted(),
                        CountA = trgHdr.m_skinCount,
                        CountB = trgHdr.m_packageCount,
                        DigestSha1Hex = Convert.ToHexString(digest),
                        HeaderHex = Convert.ToHexString(span),
                        FirstCipherBlockHex = cipherLen > 0 ? Convert.ToHexString(bytes.AsSpan(hdrSize, cipherLen)) : "",
                    });
                }
            }
        }

        return dump;
    }

    public static string DetectManifestRegion(string owDir) {
        if (File.Exists(Path.Combine(owDir, "NeacLoader.exe")) ||
            File.Exists(Path.Combine(owDir, "_retail_", "NeacLoader.exe"))) {
            return ClientCreateArgs_Tank.REGION_CN;
        }
        if (File.Exists(Path.Combine(owDir, "NexonAnalytics64.dll")) ||
            File.Exists(Path.Combine(owDir, "_retail_", "NexonAnalytics64.dll"))) {
            return ClientCreateArgs_Tank.REGION_KR;
        }
        return ClientCreateArgs_Tank.REGION_DEV;
    }
}
