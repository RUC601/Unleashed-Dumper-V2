using System.Text;
using System.Text.Json;
using UnleashedAssetSync.Crypto;
using UnleashedAssetSync.Extractors;

namespace UnleashedAssetSync;

internal static class Program {
    private static TextWriter _realStdout = Console.Out;

    private static int Main(string[] args) {
        Console.OutputEncoding = Encoding.UTF8;
        _realStdout = Console.Out;
        // Keep stdout clean for structured JSON / JSONL by redirecting any library Console.WriteLine to stderr
        Console.SetOut(Console.Error);

        if (args.Length == 0 || args[0] is "-h" or "--help" or "help") {
            PrintUsage();
            return 0;
        }

        string cmd = args[0].ToLowerInvariant();
        try {
            var opts = ParseArgs(args.Skip(1).ToArray());
            return cmd switch {
                "scan" => RunScan(opts),
                "sync" => RunSync(opts),
                "dump-manifest-headers" => RunDumpManifestHeaders(opts),
                _ => Fail($"Unknown command: {cmd}"),
            };
        } catch (Exception ex) {
            EmitJson(new {
                @event = "error",
                ok = false,
                error = ex.Message,
            });
            return 1;
        }
    }

    private static int RunScan(Dictionary<string, string> opts) {
        string owDir = RequireOpt(opts, "ow-dir");
        string assetsDir = opts.GetValueOrDefault("assets-dir", "");
        string? cmfOverride = opts.GetValueOrDefault("cmf-override");
        string? extraKeyring = opts.GetValueOrDefault("extra-keyring");
        bool forceOverride = HasFlag(opts, "force-override");
        bool includeZh = !HasFlag(opts, "no-zh");

        var (session, build, clientVer, cryptoStatus, error) = TankSession.TryOpen(
            owDir, "enUS", cmfOverride, extraKeyring, forceOverride);

        if (session == null) {
            EmitJson(new {
                schema = "unleashed-asset-scan/1",
                ok = false,
                ow_dir = owDir,
                assets_dir = assetsDir,
                client_version = clientVer,
                build_version = build,
                crypto_status = cryptoStatus,
                error = error ?? "Failed to open Overwatch CASC",
                heroes = Array.Empty<HeroDiffItem>(),
                maps = Array.Empty<MapDiffItem>(),
            });
            return cryptoStatus == "unsupported-build" ? 2 : 1;
        }

        Dictionary<ulong, string>? zhNames = null;
        if (includeZh) {
            zhNames = TryLoadZhHeroNames(owDir, cmfOverride, extraKeyring, forceOverride);
        }

        var heroes = HeroAssetExtractor.ScanHeroes(session, assetsDir, zhNames);
        var maps = MapCollisionExtractor.ScanMaps(session, assetsDir);

        EmitJson(new {
            schema = "unleashed-asset-scan/1",
            ok = true,
            ow_dir = owDir,
            assets_dir = assetsDir,
            client_version = session.ClientVersion,
            build_version = session.BuildVersion,
            region = session.Region,
            crypto_status = session.CryptoMode,
            extra_keyring_count = session.ExtraKeyringCount,
            hero_total = heroes.Count,
            hero_new_count = heroes.Count(h => h.IsNew),
            map_total = maps.Count,
            map_new_count = maps.Count(m => m.IsNew),
            heroes,
            maps,
        });
        return 0;
    }

    private static int RunSync(Dictionary<string, string> opts) {
        string owDir = RequireOpt(opts, "ow-dir");
        string assetsDir = RequireOpt(opts, "assets-dir");
        string heroesFilter = opts.GetValueOrDefault("heroes", "none");
        string mapsFilter = opts.GetValueOrDefault("maps", "none");
        string? cmfOverride = opts.GetValueOrDefault("cmf-override");
        string? extraKeyring = opts.GetValueOrDefault("extra-keyring");
        string scaffoldDir = opts.GetValueOrDefault("scaffold-dir", Path.Combine(assetsDir, "_scaffold"));
        bool overwrite = HasFlag(opts, "overwrite");
        bool forceOverride = HasFlag(opts, "force-override");
        bool includeZh = !HasFlag(opts, "no-zh");
        bool jsonl = HasFlag(opts, "jsonl-progress");

        void EmitEvent(object payload) {
            if (jsonl) EmitJsonLine(payload);
        }

        EmitEvent(new { @event = "progress", done = 0, total = 1, stage = "init", item = "Opening Overwatch CASC..." });

        var (session, build, clientVer, cryptoStatus, error) = TankSession.TryOpen(
            owDir, "enUS", cmfOverride, extraKeyring, forceOverride);

        if (session == null) {
            var failPayload = new {
                @event = "done",
                ok = false,
                build_version = build,
                client_version = clientVer,
                crypto_status = cryptoStatus,
                error = error ?? "Failed to open Overwatch CASC",
            };
            if (jsonl) EmitJsonLine(failPayload);
            else EmitJson(failPayload);
            return cryptoStatus == "unsupported-build" ? 2 : 1;
        }

        bool wantHeroes = !string.IsNullOrWhiteSpace(heroesFilter) && !heroesFilter.Equals("none", StringComparison.OrdinalIgnoreCase);
        bool wantMaps = !string.IsNullOrWhiteSpace(mapsFilter) && !mapsFilter.Equals("none", StringComparison.OrdinalIgnoreCase);

        Dictionary<ulong, string>? zhNames = null;
        if (wantHeroes && includeZh) {
            zhNames = TryLoadZhHeroNames(owDir, cmfOverride, extraKeyring, forceOverride);
        }
        var allHeroes = wantHeroes ? HeroAssetExtractor.ScanHeroes(session, assetsDir, zhNames) : [];
        var allMaps = wantMaps ? MapCollisionExtractor.ScanMaps(session, assetsDir) : [];

        var selectedHeroes = wantHeroes ? SelectHeroes(allHeroes, heroesFilter) : [];
        var selectedMaps = wantMaps ? SelectMaps(allMaps, mapsFilter) : [];

        int totalSteps = Math.Max(1, selectedHeroes.Count + selectedMaps.Count);
        int completedSteps = 0;

        var heroResults = new List<HeroSyncResult>();
        foreach (var hero in selectedHeroes) {
            EmitEvent(new {
                @event = "progress",
                done = completedSteps,
                total = totalSteps,
                stage = "hero",
                item = $"{hero.Name} ({hero.Slug})",
            });
            var hr = HeroAssetExtractor.ExtractHero(session, hero, assetsDir, overwrite);
            heroResults.Add(hr);
            completedSteps++;
        }

        string? scaffoldHpp = null;
        if (selectedHeroes.Count > 0) {
            HeroAssetExtractor.WriteHeroScaffold(selectedHeroes, scaffoldDir, session.ClientVersion);
            scaffoldHpp = Path.Combine(scaffoldDir, "hero_scaffold.hpp");
        }

        var mapResults = new List<MapSyncResult>();
        var mapExtractor = new MapCollisionExtractor();
        foreach (var map in selectedMaps) {
            EmitEvent(new {
                @event = "progress",
                done = completedSteps,
                total = totalSteps,
                stage = "map",
                item = $"{map.HexId} {map.Name}",
            });
            var mr = mapExtractor.ExtractMap(session, map, assetsDir, overwrite);
            mapResults.Add(mr);
            completedSteps++;
        }

        var summary = new {
            @event = "done",
            schema = "unleashed-asset-sync/1",
            ok = true,
            client_version = session.ClientVersion,
            build_version = session.BuildVersion,
            crypto_status = session.CryptoMode,
            assets_dir = assetsDir,
            scaffold_dir = selectedHeroes.Count > 0 ? scaffoldDir : "",
            scaffold_hpp = scaffoldHpp ?? "",
            heroes_processed = heroResults.Count,
            maps_processed = mapResults.Count,
            maps_written = mapResults.Count(m => m.Written),
            hero_results = heroResults,
            map_results = mapResults,
        };

        if (jsonl) EmitJsonLine(summary);
        else EmitJson(summary);
        return 0;
    }

    private static int RunDumpManifestHeaders(Dictionary<string, string> opts) {
        string owDir = RequireOpt(opts, "ow-dir");
        string? outPath = opts.GetValueOrDefault("out");
        string lang = opts.GetValueOrDefault("lang", "enUS");
        string? extraKeyring = opts.GetValueOrDefault("extra-keyring");
        var dump = ExternalCryptoRegistry.DumpManifestHeaders(owDir, lang, lang, extraKeyringPath: extraKeyring);
        var json = JsonSerializer.Serialize(dump, new JsonSerializerOptions { WriteIndented = true });
        if (!string.IsNullOrWhiteSpace(outPath)) {
            var dir = Path.GetDirectoryName(outPath);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            string tmp = outPath + $".tmp.{Environment.ProcessId}.{Guid.NewGuid():N}";
            try {
                File.WriteAllText(tmp, json, new UTF8Encoding(false));
                File.Move(tmp, outPath, overwrite: true);
            } finally {
                if (File.Exists(tmp)) {
                    try { File.Delete(tmp); } catch { }
                }
            }
        }
        _realStdout.WriteLine(json);
        return 0;
    }

    private static Dictionary<ulong, string>? TryLoadZhHeroNames(
        string owDir,
        string? cmfOverride,
        string? extraKeyring,
        bool forceOverride) {
        try {
            var (zhSession, _, _, _, _) = TankSession.TryOpen(owDir, "zhCN", cmfOverride, extraKeyring, forceOverride);
            if (zhSession == null || !zhSession.TrackedFiles.TryGetValue(0x75, out var heroGuids)) return null;
            var map = new Dictionary<ulong, string>();
            foreach (var guid in heroGuids) {
                var stu = zhSession.GetInstance<TankLib.STU.Types.STUHero>(guid);
                if (stu == null || stu.m_64DC571F == 0) continue;
                var name = zhSession.GetString(stu.m_0EDCE350);
                if (!string.IsNullOrWhiteSpace(name)) map[guid] = name;
            }
            return map;
        } catch {
            return null;
        }
    }

    private static List<HeroDiffItem> SelectHeroes(List<HeroDiffItem> all, string filter) {
        if (string.IsNullOrWhiteSpace(filter) || filter.Equals("none", StringComparison.OrdinalIgnoreCase)) return [];
        if (filter.Equals("all", StringComparison.OrdinalIgnoreCase)) return all;
        if (filter.Equals("new", StringComparison.OrdinalIgnoreCase)) return all.Where(h => h.IsNew).ToList();
        var set = filter.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        return all.Where(h => set.Contains(h.Slug) || set.Contains(h.Name) || set.Contains(h.HeroLowHex)).ToList();
    }

    private static List<MapDiffItem> SelectMaps(List<MapDiffItem> all, string filter) {
        if (string.IsNullOrWhiteSpace(filter) || filter.Equals("none", StringComparison.OrdinalIgnoreCase)) return [];
        if (filter.Equals("all", StringComparison.OrdinalIgnoreCase)) return all;
        if (filter.Equals("new", StringComparison.OrdinalIgnoreCase)) return all.Where(m => m.IsNew).ToList();
        var set = filter.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        return all.Where(m => set.Contains(m.HexId) || set.Contains(m.Name) || set.Contains(m.TriFilename)).ToList();
    }

    private static readonly HashSet<string> ValueOptions = new(StringComparer.OrdinalIgnoreCase) {
        "ow-dir",
        "assets-dir",
        "cmf-override",
        "extra-keyring",
        "heroes",
        "maps",
        "scaffold-dir",
        "out",
        "lang",
    };

    private static Dictionary<string, string> ParseArgs(string[] args) {
        var dict = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        for (int i = 0; i < args.Length; ++i) {
            string a = args[i];
            if (!a.StartsWith("--")) continue;
            string key = a[2..];
            int eq = key.IndexOf('=');
            if (eq > 0) {
                dict[key[..eq]] = key[(eq + 1)..];
            } else if (ValueOptions.Contains(key)) {
                if (i + 1 >= args.Length || args[i + 1].StartsWith("--")) {
                    throw new ArgumentException($"Missing value for option --{key}");
                }
                dict[key] = args[++i];
            } else if (i + 1 < args.Length && !args[i + 1].StartsWith("--")) {
                dict[key] = args[++i];
            } else {
                dict[key] = "true";
            }
        }
        return dict;
    }

    private static bool HasFlag(Dictionary<string, string> opts, string key) =>
        opts.TryGetValue(key, out var val) && !val.Equals("false", StringComparison.OrdinalIgnoreCase);

    private static string RequireOpt(Dictionary<string, string> opts, string key) {
        if (!opts.TryGetValue(key, out var val) || string.IsNullOrWhiteSpace(val)) {
            throw new ArgumentException($"Missing required option --{key}");
        }
        return val;
    }

    private static void EmitJson(object payload) {
        _realStdout.WriteLine(JsonSerializer.Serialize(payload, new JsonSerializerOptions { WriteIndented = true }));
        _realStdout.Flush();
    }

    private static void EmitJsonLine(object payload) {
        _realStdout.WriteLine(JsonSerializer.Serialize(payload));
        _realStdout.Flush();
    }

    private static int Fail(string message) {
        Console.Error.WriteLine(message);
        return 1;
    }

    private static void PrintUsage() {
        _realStdout.WriteLine("""
UnleashedAssetSync - Local static Overwatch CASC asset extractor for UN

Commands:
  scan --ow-dir <dir> [--assets-dir <dir>] [--cmf-override <json>] [--extra-keyring <txt>] [--force-override] [--no-zh]
  sync --ow-dir <dir> --assets-dir <dir> [--heroes new|all|none|<slugs>] [--maps new|all|none|<hexIds>]
       [--scaffold-dir <dir>] [--overwrite] [--cmf-override <json>] [--extra-keyring <txt>] [--force-override] [--no-zh] [--jsonl-progress]
  dump-manifest-headers --ow-dir <dir> [--out <json>] [--lang enUS] [--extra-keyring <txt>]
""");
    }
}
