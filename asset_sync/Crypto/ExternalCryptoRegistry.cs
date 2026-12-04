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

internal sealed record SolvedFormula(int KeyInit, int KeyStep, int IvInit, int IvStep, int IvMix);

internal static class BlizzardFormulaSolver {
    // Blizzard's Tank CMF/TRG codegen picks from a small finite family of init/step/mix primitives across builds.
    // Given the 512-byte keytable extracted from Overwatch.exe + the first 80 encrypted bytes of root CMF,
    // AssetPackageManifest.Entry[] starts with m_index = 1, 2, 3, 4 at offsets 0, 20, 40, 60 (AES blocks 0..3).
    // Blocks 1..3 validate the 32-byte Key independently of IV (96-bit known-plaintext oracle);
    // Block 0 (offset 0 == 1) then validates the 16-byte IV.
    private const int KeyInitCount = 5;
    private const int KeyStepCount = 6;
    private const int IvInitCount = 6;
    private const int IvStepCount = 7;
    private const int IvMixCount = 6;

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
                _ => unchecked(kidx + 3),
            };
        }
        return buffer;
    }

    public static byte[] ComputeIv(byte[] kt, uint buildVersion, int countA, byte[] digest, int length, int initId, int stepId, int mixId) {
        var buffer = new byte[length];
        uint okidx = initId switch {
            0 => kt[countA & 511],
            1 => kt[buildVersion & 511],
            2 => unchecked((uint)(length * buildVersion)),
            3 => kt[(digest[7] * kt[0]) & 511],
            4 => unchecked((uint)(digest[7] + countA) & 511),
            5 => kt[(length + 256) & 511],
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
            }
        }
        return buffer;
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
        // Decrypt block 0 once with zero IV -> rawBlock0 ^ IV == plainBlock0 -> need (rawBlock0[0..3] ^ IV[0..3]) == 1
        var rawBlock0 = new byte[16];
        using (var aes = Aes.Create()) {
            aes.Key = solvedKey;
            aes.IV = zeroIv;
            aes.Mode = CipherMode.CBC;
            aes.Padding = PaddingMode.None;
            using var dec = aes.CreateDecryptor();
            dec.TransformBlock(cipher, 0, 16, rawBlock0, 0);
        }

        for (int ii = 0; ii < IvInitCount; ++ii) {
            for (int ist = 0; ist < IvStepCount; ++ist) {
                for (int im = 0; im < IvMixCount; ++im) {
                    var iv = ComputeIv(kt, rootCmf.BuildVersion, rootCmf.CountA, digest, 16, ii, ist, im);
                    uint idx0 =
                        (uint)(rawBlock0[0] ^ iv[0]) |
                        ((uint)(rawBlock0[1] ^ iv[1]) << 8) |
                        ((uint)(rawBlock0[2] ^ iv[2]) << 16) |
                        ((uint)(rawBlock0[3] ^ iv[3]) << 24);
                    if (idx0 == 1) {
                        return new SolvedFormula(solvedKeyInit, solvedKeyStep, ii, ist, im);
                    }
                }
            }
        }

        // Even if IV formula was novel, Key is solved (TACTLib tolerates Entry[0] IV mismatch with warning)
        return new SolvedFormula(solvedKeyInit, solvedKeyStep, 0, 0, 0);
    }

    public static SolvedFormula PresetToFormula(string preset) => preset switch {
        "154504" => new SolvedFormula(2, 2, 2, 2, 3),
        "154088" => new SolvedFormula(3, 3, 3, 1, 1),
        "153619" => new SolvedFormula(2, 3, 3, 4, 2),
        "153264" => new SolvedFormula(2, 4, 4, 3, 4),
        "152736" => new SolvedFormula(1, 1, 1, 3, 4),
        "154905" or _ => new SolvedFormula(0, 0, 0, 0, 0),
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
            _keytable = Convert.FromHexString(cfg.KeytableHex.Trim());
        }
        foreach (var entry in cfg.ManifestKeys) {
            if (!string.Equals(entry.Type, "cmf", StringComparison.OrdinalIgnoreCase)) continue;
            if (!string.IsNullOrWhiteSpace(entry.KeyHex)) {
                var key = Convert.FromHexString(entry.KeyHex.Trim());
                _keyByHeader[(entry.BuildVersion, entry.CountA, entry.CountB)] = key;
                _fallbackKey ??= key;
            }
            if (!string.IsNullOrWhiteSpace(entry.IvHex) && !string.IsNullOrWhiteSpace(entry.DigestSha1Hex)) {
                _ivByDigest[entry.DigestSha1Hex.Trim()] = Convert.FromHexString(entry.IvHex.Trim());
            }
        }
    }

    public byte[] Key(CMFHeader header, int length) {
        if (_keyByHeader.TryGetValue((header.m_buildVersion, header.m_dataCount, header.m_entryCount), out var exact)) {
            return exact[..length];
        }
        if (_fallbackKey != null && _keytable == null) {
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
            return exact[..length];
        }
        if (_keytable is { Length: 512 }) {
            return BlizzardFormulaSolver.ComputeIv(_keytable, header.m_buildVersion, header.m_dataCount, digest, length, _formula.IvInit, _formula.IvStep, _formula.IvMix);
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
            _keytable = Convert.FromHexString(cfg.KeytableHex.Trim());
        }
        foreach (var entry in cfg.ManifestKeys) {
            if (!string.Equals(entry.Type, "trg", StringComparison.OrdinalIgnoreCase)) continue;
            if (!string.IsNullOrWhiteSpace(entry.KeyHex)) {
                var key = Convert.FromHexString(entry.KeyHex.Trim());
                _keyByHeader[(entry.BuildVersion, entry.CountA)] = key;
                _fallbackKey ??= key;
            }
            if (!string.IsNullOrWhiteSpace(entry.IvHex) && !string.IsNullOrWhiteSpace(entry.DigestSha1Hex)) {
                _ivByDigest[entry.DigestSha1Hex.Trim()] = Convert.FromHexString(entry.IvHex.Trim());
            }
        }
    }

    public byte[] Key(TRGHeader header, int length) {
        if (_keyByHeader.TryGetValue((header.m_buildVersion, header.m_skinCount), out var exact)) {
            return exact[..length];
        }
        if (_fallbackKey != null && _keytable == null) {
            return _fallbackKey[..length];
        }
        if (_keytable is { Length: 512 }) {
            return BlizzardFormulaSolver.ComputeKey(_keytable, header.m_buildVersion, header.m_skinCount, length, _formula.KeyInit, _formula.KeyStep);
        }
        throw new InvalidOperationException($"No TRG key override available for build {header.m_buildVersion}");
    }

    public byte[] IV(TRGHeader header, byte[] digest, int length) {
        var digestHex = Convert.ToHexString(digest);
        if (_ivByDigest.TryGetValue(digestHex, out var exact)) {
            return exact[..length];
        }
        if (_keytable is { Length: 512 }) {
            return BlizzardFormulaSolver.ComputeIv(_keytable, header.m_buildVersion, header.m_skinCount, digest, length, _formula.IvInit, _formula.IvStep, _formula.IvMix);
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

    public static bool HasBuiltInProvider(uint buildVersion) {
        EnsureBaseProvidersInitialized();
        var cmfMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ICMFEncryptionProc));
        var trgMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ITRGEncryptionProc));
        return cmfMap.ContainsKey(buildVersion) && trgMap.ContainsKey(buildVersion);
    }

    public static CmfOverrideConfig? ApplyCmfOverride(string? overridePath, bool forceOverride, string? owDir = null) {
        if (string.IsNullOrWhiteSpace(overridePath) || !File.Exists(overridePath)) {
            return null;
        }
        var json = File.ReadAllText(overridePath);
        var cfg = JsonSerializer.Deserialize<CmfOverrideConfig>(json)
                  ?? throw new InvalidDataException($"Invalid cmf_override JSON: {overridePath}");

        uint targetBuild = cfg.BuildVersion;
        ManifestHeaderDump? probedHeaders = null;
        if (!string.IsNullOrWhiteSpace(owDir)) {
            try {
                probedHeaders = DumpManifestHeaders(owDir);
                if (targetBuild == 0) targetBuild = probedHeaders.BuildVersion;
            } catch {
                // fallback to preset if header dump fails
            }
        }
        if (targetBuild == 0) {
            throw new InvalidDataException("cmf_override.json missing non-zero build_version (and could not detect from CASC)");
        }
        cfg.BuildVersion = targetBuild;

        SolvedFormula formula = BlizzardFormulaSolver.PresetToFormula(cfg.FormulaPreset ?? "154905");
        if (string.Equals(cfg.FormulaPreset ?? "auto", "auto", StringComparison.OrdinalIgnoreCase)
            && !string.IsNullOrWhiteSpace(cfg.KeytableHex)
            && probedHeaders != null) {
            var kt = Convert.FromHexString(cfg.KeytableHex.Trim());
            var rootCmf = probedHeaders.Manifests.FirstOrDefault(m => m.Type == "cmf" && m.Encrypted && m.CountB >= 4);
            if (rootCmf != null) {
                var solved = BlizzardFormulaSolver.TrySolveFromRootCmf(kt, rootCmf);
                if (solved != null) formula = solved;
            }
        }

        EnsureBaseProvidersInitialized();
        var cmfMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ICMFEncryptionProc));
        var trgMap = GetManifestProvidersForProductAndInterface(TACTProduct.Overwatch, typeof(ITRGEncryptionProc));

        var cmfProvider = new ExternalCmfProvider(cfg, formula);
        var trgProvider = new ExternalTrgProvider(cfg, formula);

        var targetBuilds = new HashSet<uint> { cfg.BuildVersion };
        if (probedHeaders != null && probedHeaders.BuildVersion != 0) {
            targetBuilds.Add(probedHeaders.BuildVersion);
        }
        foreach (uint b in targetBuilds) {
            if (forceOverride || !cmfMap.ContainsKey(b)) {
                AddProvider(TACTProduct.Overwatch, typeof(ICMFEncryptionProc), cmfProvider, b);
            }
            if (forceOverride || !trgMap.ContainsKey(b)) {
                AddProvider(TACTProduct.Overwatch, typeof(ITRGEncryptionProc), trgProvider, b);
            }
        }
        return cfg;
    }

    public static int LoadExtraKeyring(ClientHandler client, string? extraKeyringPath) {
        if (string.IsNullOrWhiteSpace(extraKeyringPath) || !File.Exists(extraKeyringPath)) {
            return 0;
        }
        var keyring = client.ConfigHandler?.Keyring;
        if (keyring == null) return 0;

        int loaded = 0;
        foreach (var rawLine in File.ReadLines(extraKeyringPath)) {
            var line = rawLine.Split('#')[0].Trim();
            if (string.IsNullOrWhiteSpace(line)) continue;
            var parts = line.Split([' ', '\t'], StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 2) continue;
            if (parts.Length >= 3 && parts[2] == "0") continue;
            if (!ulong.TryParse(parts[0], NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var keyId)) continue;
            var keyBytes = Convert.FromHexString(parts[1]);
            keyring.AddKey(keyId, keyBytes);
            keyring.AddKey(BinaryPrimitives.ReverseEndianness(keyId), keyBytes);
            loaded++;
        }
        return loaded;
    }

    public static ManifestHeaderDump DumpManifestHeaders(string owDir, string textLang = "enUS", string speechLang = "enUS", string? region = null) {
        var detectedRegion = region ?? DetectManifestRegion(owDir);
        var args = new ClientCreateArgs {
            TextLanguage = textLang,
            SpeechLanguage = speechLang,
            Online = false,
            HandlerArgs = new ClientCreateArgs_Tank {
                ManifestRegion = detectedRegion,
                LoadManifest = false,
            },
        };
        var client = new ClientHandler(owDir, args);
        var tank = client.ProductHandler as ProductHandler_Tank
                   ?? throw new InvalidOperationException($"Not an Overwatch installation: {owDir}");

        client.InstallationInfo.Values.TryGetValue("Version", out var clientVersion);
        var dump = new ManifestHeaderDump {
            ClientVersion = clientVersion ?? "",
        };

        foreach (var rf in tank.m_rootFiles) {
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
                int cipherLen = Math.Min(80, Math.Max(0, bytes.Length - 48));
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
                    int cipherLen = Math.Min(80, Math.Max(0, bytes.Length - hdrSize));
                    dump.Manifests.Add(new ManifestHeaderDumpItem {
                        Name = fileName,
                        Type = "trg",
                        BuildVersion = trgHdr.m_buildVersion,
                        Encrypted = trgHdr.IsEncrypted(),
                        CountA = trgHdr.m_skinCount,
                        CountB = 0,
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
