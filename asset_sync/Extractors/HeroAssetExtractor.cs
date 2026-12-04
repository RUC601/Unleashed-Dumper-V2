using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using TankLib;
using TankLib.STU.Types;
using TankLib.STU.Types.Enums;
using UnleashedAssetSync.Imaging;

namespace UnleashedAssetSync.Extractors;

public sealed class HeroAbilityInfo {
    [JsonPropertyName("guid")] public string Guid { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("slug")] public string Slug { get; set; } = "";
    [JsonPropertyName("category")] public string Category { get; set; } = "";
    [JsonPropertyName("texture_guid")] public string TextureGuid { get; set; } = "";
    [JsonPropertyName("texture_guid_u64")] [JsonIgnore] public ulong TextureGuidU64 { get; set; }
    [JsonPropertyName("exists")] public bool Exists { get; set; }
}

public sealed class HeroDiffItem {
    [JsonPropertyName("hero_id_hex")] public string HeroIdHex { get; set; } = "";
    [JsonPropertyName("hero_low_hex")] public string HeroLowHex { get; set; } = "";
    [JsonPropertyName("guid")] public string Guid { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("zh_name")] public string? ZhName { get; set; }
    [JsonPropertyName("slug")] public string Slug { get; set; } = "";
    [JsonPropertyName("role")] public string Role { get; set; } = "";
    [JsonPropertyName("portrait_slot")] public string PortraitSlot { get; set; } = "";
    [JsonPropertyName("portrait_texture_guid")] public string PortraitTextureGuid { get; set; } = "";
    [JsonIgnore] public ulong PortraitTextureGuidU64 { get; set; }
    [JsonPropertyName("has_avatar")] public bool HasAvatar { get; set; }
    [JsonPropertyName("has_overlay")] public bool HasOverlay { get; set; }
    [JsonPropertyName("ability_total")] public int AbilityTotal { get; set; }
    [JsonPropertyName("ability_missing")] public int AbilityMissing { get; set; }
    [JsonPropertyName("is_new")] public bool IsNew { get; set; }
    [JsonPropertyName("abilities")] public List<HeroAbilityInfo> Abilities { get; set; } = [];
}

public sealed class HeroSyncResult {
    [JsonPropertyName("slug")] public string Slug { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("hero_id_hex")] public string HeroIdHex { get; set; } = "";
    [JsonPropertyName("avatar_written")] public bool AvatarWritten { get; set; }
    [JsonPropertyName("overlay_written")] public bool OverlayWritten { get; set; }
    [JsonPropertyName("abilities_written")] public int AbilitiesWritten { get; set; }
    [JsonPropertyName("abilities_skipped")] public int AbilitiesSkipped { get; set; }
    [JsonPropertyName("warnings")] public List<string> Warnings { get; set; } = [];
}

public static class HeroAssetExtractor {
    private const ulong PortraitSlotPrimary = 0x0000000040C7UL;
    private const ulong PortraitSlotFallback = 0x0000000040C8UL;
    private const ulong HeroIdPrefix = 0x02E0000000000000UL;

    private static readonly Dictionary<string, string> KnownSlugOverrides = new(StringComparer.OrdinalIgnoreCase) {
        ["D.Va"] = "dva",
        ["Soldier: 76"] = "soldier-76",
        ["Soldier 76"] = "soldier-76",
        ["Lúcio"] = "lucio",
        ["Torbjörn"] = "torbjorn",
        ["Junker Queen"] = "junker-queen",
        ["Wrecking Ball"] = "wrecking-ball",
        ["Jetpack Cat"] = "jetpack-cat",
        ["D.Mon"] = "dmon",
    };

    public static List<HeroDiffItem> ScanHeroes(
        TankSession session,
        string assetsDir,
        Dictionary<ulong, string>? zhNames = null) {
        var list = new List<HeroDiffItem>();
        if (!session.TrackedFiles.TryGetValue(0x75, out var heroGuids)) return list;

        var seenSlugs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        foreach (var guid in heroGuids.OrderBy(teResourceGUID.Index)) {
            var stu = session.GetInstance<STUHero>(guid);
            if (stu == null || stu.m_64DC571F == 0) continue; // playable heroes only (IsHero == true)

            var name = session.GetString(stu.m_0EDCE350);
            if (string.IsNullOrWhiteSpace(name)) continue;

            var slug = MakeSlug(name);
            if (string.IsNullOrEmpty(slug) || !seenSlugs.Add(slug)) continue;

            uint lowIndex = teResourceGUID.Index(guid);
            ulong heroId = HeroIdPrefix | lowIndex;
            string role = ResolveRole(session, stu.m_category);

            ulong portraitTex = 0;
            string portraitSlot = "";
            if (stu.m_8203BFE1 != null) {
                foreach (var img in stu.m_8203BFE1) {
                    if (teResourceGUID.Index(img.m_id) == PortraitSlotPrimary && img.m_texture != 0) {
                        portraitTex = img.m_texture;
                        portraitSlot = teResourceGUID.AsString(img.m_id);
                        break;
                    }
                }
                if (portraitTex == 0) {
                    foreach (var img in stu.m_8203BFE1) {
                        if (teResourceGUID.Index(img.m_id) == PortraitSlotFallback && img.m_texture != 0) {
                            portraitTex = img.m_texture;
                            portraitSlot = teResourceGUID.AsString(img.m_id);
                            break;
                        }
                    }
                }
            }

            var abilities = CollectAbilities(session, stu, assetsDir, slug);
            bool hasAssetsDir = !string.IsNullOrWhiteSpace(assetsDir);
            string heroDir = hasAssetsDir ? Path.Combine(assetsDir, "heroes", slug) : "";
            bool hasAvatar = hasAssetsDir && File.Exists(Path.Combine(heroDir, "avatar.png"));
            bool hasOverlay = hasAssetsDir && File.Exists(Path.Combine(heroDir, "avatar-overlay.png"));
            int missingAbilities = abilities.Count(a => !a.Exists);

            string? zhName = null;
            zhNames?.TryGetValue(guid, out zhName);

            list.Add(new HeroDiffItem {
                HeroIdHex = $"0x{heroId:X16}",
                HeroLowHex = $"0x{lowIndex:X3}",
                Guid = teResourceGUID.AsString(guid),
                Name = name,
                ZhName = zhName,
                Slug = slug,
                Role = role,
                PortraitSlot = portraitSlot,
                PortraitTextureGuid = portraitTex != 0 ? teResourceGUID.AsString(portraitTex) : "",
                PortraitTextureGuidU64 = portraitTex,
                HasAvatar = hasAvatar,
                HasOverlay = hasOverlay,
                AbilityTotal = abilities.Count,
                AbilityMissing = missingAbilities,
                IsNew = !hasAvatar || !hasOverlay || missingAbilities > 0,
                Abilities = abilities,
            });
        }

        // Sort new/incomplete heroes first, then alphabetically by slug
        return list.OrderByDescending(h => h.IsNew).ThenBy(h => h.Slug, StringComparer.OrdinalIgnoreCase).ToList();
    }

    public static HeroSyncResult ExtractHero(
        TankSession session,
        HeroDiffItem hero,
        string assetsDir,
        bool overwrite) {
        var res = new HeroSyncResult {
            Slug = hero.Slug,
            Name = hero.Name,
            HeroIdHex = hero.HeroIdHex,
        };

        string heroDir = Path.Combine(assetsDir, "heroes", hero.Slug);
        string avatarPath = Path.Combine(heroDir, "avatar.png");
        string overlayPath = Path.Combine(heroDir, "avatar-overlay.png");

        bool needAvatar = overwrite || !File.Exists(avatarPath);
        bool needOverlay = overwrite || !File.Exists(overlayPath);

        if ((needAvatar || needOverlay) && hero.PortraitTextureGuidU64 != 0) {
            try {
                using var rawPortrait = TextureDecoder.DecodeTexture(hero.PortraitTextureGuidU64, session.OpenFile, processIcon: true);
                if (rawPortrait == null) {
                    res.Warnings.Add($"Portrait texture {hero.PortraitTextureGuid} unavailable (missing or encrypted key)");
                } else {
                    using var uiPortrait = PortraitProcessor.BuildUiPortrait(rawPortrait);
                    if (needAvatar) {
                        PortraitProcessor.SavePngAtomic(uiPortrait, avatarPath);
                        res.AvatarWritten = true;
                    }
                    if (needOverlay) {
                        using var overlayPortrait = PortraitProcessor.BuildOverlayPortrait(uiPortrait);
                        PortraitProcessor.SavePngAtomic(overlayPortrait, overlayPath);
                        res.OverlayWritten = true;
                    }
                }
            } catch (Exception ex) {
                res.Warnings.Add($"Portrait processing failed for {hero.Slug}: {ex.Message}");
            }
        } else if (hero.PortraitTextureGuidU64 == 0) {
            res.Warnings.Add($"No 40C7/40C8 portrait slot found for {hero.Slug}");
        }

        string abilityDir = Path.Combine(assetsDir, "ability-icons", hero.Slug);
        foreach (var ability in hero.Abilities) {
            if (ability.TextureGuidU64 == 0 || string.IsNullOrEmpty(ability.Slug)) continue;
            string outPath = Path.Combine(abilityDir, $"{ability.Slug}.png");
            if (!overwrite && File.Exists(outPath)) {
                res.AbilitiesSkipped++;
                continue;
            }
            try {
                using var iconImg = TextureDecoder.DecodeTexture(ability.TextureGuidU64, session.OpenFile, processIcon: false);
                if (iconImg == null) {
                    res.Warnings.Add($"Ability icon '{ability.Slug}' ({ability.TextureGuid}) unavailable");
                    continue;
                }
                PortraitProcessor.SavePngAtomic(iconImg, outPath);
                res.AbilitiesWritten++;
            } catch (Exception ex) {
                res.Warnings.Add($"Ability icon '{ability.Slug}' decode failed: {ex.Message}");
            }
        }

        return res;
    }

    public static void WriteHeroScaffold(
        IEnumerable<HeroDiffItem> extractedHeroes,
        string scaffoldDir,
        string clientVersion) {
        var heroes = extractedHeroes.ToList();
        if (heroes.Count == 0) return;

        Directory.CreateDirectory(scaffoldDir);
        string jsonPath = Path.Combine(scaffoldDir, "hero_scaffold.json");
        string hppPath = Path.Combine(scaffoldDir, "hero_scaffold.hpp");

        var jsonOpts = new JsonSerializerOptions { WriteIndented = true };
        WriteTextAtomic(jsonPath, JsonSerializer.Serialize(new {
            schema = "unleashed-hero-scaffold/1",
            generated_utc = DateTime.UtcNow.ToString("O"),
            client_version = clientVersion,
            heroes,
        }, jsonOpts));

        var sb = new StringBuilder();
        sb.AppendLine("// Auto-generated by UnleashedAssetSync from local Overwatch CASC");
        sb.AppendLine($"// Client: {clientVersion} | Generated UTC: {DateTime.UtcNow:yyyy-MM-dd HH:mm:ss}Z");
        sb.AppendLine("// Paste relevant entries into:");
        sb.AppendLine("//   1) include/Game/GameData.hpp      (kHeroIds)");
        sb.AppendLine("//   2) include/Game/AbilityIcons.hpp  (kHeroAbilityIcons)");
        sb.AppendLine();
        sb.AppendLine("// === 1. GameData.hpp (kHeroIds) ===");
        foreach (var h in heroes) {
            var zh = string.IsNullOrWhiteSpace(h.ZhName) ? "" : $" | ZH: {h.ZhName}";
            sb.AppendLine($"    // {h.Guid} | Role: {h.Role}{zh}");
            sb.AppendLine($"    {{ \"{EscapeCpp(h.Name)}\", MakeHeroId({h.HeroLowHex}) }},");
        }

        sb.AppendLine();
        sb.AppendLine("// === 2. AbilityIcons.hpp (kHeroAbilityIcons) ===");
        foreach (var h in heroes) {
            var actives = h.Abilities.Where(a => a.Category == "Ability").Select(a => a.Slug).Distinct().ToList();
            var ult = h.Abilities.FirstOrDefault(a => a.Category == "UltimateAbility")?.Slug ?? "TODO_ULT";
            var ab1 = actives.Count > 0 ? actives[0] : "TODO_ABILITY_1";
            var ab2 = actives.Count > 1 ? actives[1] : "TODO_ABILITY_2";
            sb.AppendLine($"    // {h.Name} ({h.Slug}) - Extracted icons: {string.Join(", ", h.Abilities.Select(a => $"{a.Slug}[{a.Category}]"))}");
            sb.AppendLine($"    {{ \"{h.Slug}\", \"{ab1}\", \"{ab2}\", \"{ult}\" }},");
        }

        WriteTextAtomic(hppPath, sb.ToString());
    }

    private static void WriteTextAtomic(string destinationPath, string content) {
        var dir = Path.GetDirectoryName(destinationPath);
        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
        string tmp = destinationPath + $".tmp.{Environment.ProcessId}.{Guid.NewGuid():N}";
        try {
            File.WriteAllText(tmp, content, new UTF8Encoding(false));
            File.Move(tmp, destinationPath, overwrite: true);
        } finally {
            if (File.Exists(tmp)) {
                try { File.Delete(tmp); } catch { }
            }
        }
    }

    private static List<HeroAbilityInfo> CollectAbilities(
        TankSession session,
        STUHero stu,
        string assetsDir,
        string heroSlug) {
        var result = new List<HeroAbilityInfo>();
        var seenSlugs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void TryAddLoadout(ulong loadoutGuid, string? categoryOverride = null) {
            var loadout = session.GetInstance<STULoadout>(loadoutGuid);
            if (loadout == null || loadout.m_texture == 0) return;

            var name = session.GetString(loadout.m_name);
            if (string.IsNullOrWhiteSpace(name)) return;

            var slug = MakeSlug(name);
            if (string.IsNullOrEmpty(slug) || !seenSlugs.Add(slug)) return;

            var category = categoryOverride ?? loadout.m_category.ToString();
            bool exists = !string.IsNullOrWhiteSpace(assetsDir) &&
                          File.Exists(Path.Combine(assetsDir, "ability-icons", heroSlug, $"{slug}.png"));

            result.Add(new HeroAbilityInfo {
                Guid = teResourceGUID.AsString(loadoutGuid),
                Name = name,
                Slug = slug,
                Category = category,
                TextureGuid = teResourceGUID.AsString(loadout.m_texture),
                TextureGuidU64 = loadout.m_texture,
                Exists = exists,
            });
        }

        if (stu.m_heroLoadout != null) {
            foreach (var loadoutGuid in stu.m_heroLoadout) {
                TryAddLoadout(loadoutGuid);
            }
        }

        if (stu.m_ECBDC792 != 0) {
            var perkSet = session.GetInstance<STU_B6011D9E>(stu.m_ECBDC792);
            if (perkSet?.m_D75CF0AF != null) {
                foreach (var perkGuid in perkSet.m_D75CF0AF) {
                    var basePerk = session.GetInstance<STU_DF0481B0>(perkGuid);
                    if (basePerk is STU_42B75C40 perk && perk.m_loadout != 0) {
                        TryAddLoadout(perk.m_loadout, "Perk");
                    }
                }
            }
        } else if (stu.m_B25192D9 != null) {
            foreach (var perkGuid in stu.m_B25192D9) {
                var basePerk = session.GetInstance<STU_DF0481B0>(perkGuid);
                if (basePerk is STU_42B75C40 perk && perk.m_loadout != 0) {
                    TryAddLoadout(perk.m_loadout, "Perk");
                }
            }
        }

        return result;
    }

    private static string ResolveRole(TankSession session, ulong categoryGuid) {
        if (categoryGuid == 0) return "Unknown";
        uint idx = teResourceGUID.Index(categoryGuid);
        return idx switch {
            0x84E or 0x02 => "Damage",
            0x850 or 0x03 => "Tank",
            0x851 or 0x04 => "Support",
            _ => $"0x{idx:X}",
        };
    }

    public static string MakeSlug(string raw) {
        if (KnownSlugOverrides.TryGetValue(raw.Trim(), out var mapped)) {
            return mapped;
        }
        // Strip diacritics (e.g. Lúcio -> Lucio, Torbjörn -> Torbjorn)
        var decomposed = raw.Normalize(NormalizationForm.FormD);
        var sb = new StringBuilder(decomposed.Length);
        foreach (char c in decomposed) {
            if (CharUnicodeInfo.GetUnicodeCategory(c) != UnicodeCategory.NonSpacingMark) {
                sb.Append(c);
            }
        }
        var ascii = sb.ToString().Normalize(NormalizationForm.FormC).ToLowerInvariant();
        ascii = ascii.Replace("'", "").Replace("\u2019", "").Replace(".", "");
        ascii = Regex.Replace(ascii, @"[^a-z0-9]+", "-").Trim('-');
        return ascii;
    }

    private static string EscapeCpp(string s) => s.Replace("\\", "\\\\").Replace("\"", "\\\"");
}
