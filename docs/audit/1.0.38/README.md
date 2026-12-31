# MegaBasterd2 1.0.38 language audit

[Release](https://github.com/tonikelope/megabasterd/releases/tag/1.0.38) / [Style guide and glossary](../../localization.md) / [Translation previews and recovery](../../desktop-build.md#preview-a-translation)

The review changed **41 English messages and 13,518 translations**. Select a language below to open its complete message history, including unchanged entries and references to the code that uses each message.

## Scope and method

The baseline was [1.0.37](https://github.com/tonikelope/megabasterd/tree/08c275d). The localization changes ended at [2dfdb6c](https://github.com/tonikelope/megabasterd/tree/2dfdb6c), before the version bump. English lives in QML and C++. Each of the 30 translation catalogs started with the same 940 context and source pairs. Reviewers checked the controls, actions, states, help text and error paths that use them.

Of those 940 entries, 46 had no production caller. Of the 894 in use, one described translation previews as session-only and was retired. The remaining 893 have a direct comparison. Seven new messages cover translation persistence (four), mailbox navigation (two) and a history removal error (one). That leaves 900 active messages per language.

AI agents working in language groups reviewed the texts. Different agents then read the first round of edits and a selection of high-risk messages, covering 18,164 distinct translation entries and the 899 English messages available at that point. Later refinements and the final addition did not receive another complete independent pass. Native speakers have not signed off on every entry. The final column identifies areas where their feedback would be particularly useful.

## Results by language

**Initial** includes unused entries. **In use** counts the original messages reviewed in context. **Final** gives reviewed versus active messages. **Revised** counts changes to comparable text, including style edits, excluding additions and removals. Changing only the English source does not inflate the translation count. **Second** refers to the intermediate review described above. **Pass** covers source parity, compilation where applicable, startup and live switching.

|Language and CSV|Initial|In use|Final|Revised|Second|Main changes|Checks|Native feedback requested|
|---|---:|---:|---:|---:|---:|---|---|---|
|[English (en)](messages/en.csv)|940|894|900/900|41|899|Ambiguous commands, access, recovery, conditions|Pass|Short label for the count of jobs using SmartProxy|
|[Afrikaans (af_ZA)](messages/af_ZA.csv)|940|894|900/900|483|613|Queues, parallel transfers, playback|Pass|Oordragkanaal and waglys|
|[Bulgarian (bg_BG)](messages/bg_BG.csv)|940|894|900/900|499|638|Connections, diagnostics, long settings labels|Pass|Command tone and short proxy labels|
|[Catalan (ca_ES)](messages/ca_ES.csv)|940|894|900/900|547|673|Cancellation, folders, settings|Pass|Deixa-ho for both tasks and dialogs|
|[Czech (cs_CZ)](messages/cs_CZ.csv)|940|894|900/900|470|621|Queue states, credentials, commands|Pass|Distinction between Zmrazit and Pozdržet|
|[Danish (da_DK)](messages/da_DK.csv)|940|894|900/900|432|590|Sign-in, routing, status messages|Pass|Routing as a loanword and the system credential store|
|[German (de_DE)](messages/de_DE.csv)|940|894|900/900|442|599|Local removal, retries, integrity, credentials|Pass|Anmeldedatenspeicher outside Windows|
|[Greek (el_GR)](messages/el_GR.csv)|940|894|900/900|491|631|Logs, connections, proxy options|Pass|Short labels for buffering and parallel transfers|
|[Spanish (es)](messages/es.csv)|940|894|900/900|149|435|Account access, history, conditions, recovery|Pass|Slot versus conexión in different controls|
|[Finnish (fi_FI)](messages/fi_FI.csv)|940|894|900/900|467|622|Inflection, connections, transfers|Pass|SmartProxy inflection and siirtopaikka|
|[French (fr_FR)](messages/fr_FR.csv)|940|894|900/900|447|590|Credential storage, reconnection, actions|Pass|Cross-platform name for the credential store|
|[Scottish Gaelic (gd_GB)](messages/gd_GB.csv)|940|894|900/900|515|639|Agreement, counters, long controls|Pass|Priority review of inflection, counts and technical vocabulary|
|[Galician (gl_ES)](messages/gl_ES.csv)|940|894|900/900|505|641|Routing, playback, file actions|Pass|Reprodución en continuo and routing|
|[Hungarian (hu_HU)](messages/hu_HU.csv)|940|894|900/900|498|637|Compounds, links, long status messages|Pass|Hitelesítőadat-tároló in narrow controls|
|[Italian (it_IT)](messages/it_IT.csv)|940|894|900/900|285|528|Theme, tray, notifications, accounts, uploads, exit|Pass|System language label and use of upload|
|[Japanese (ja_JP)](messages/ja_JP.csv)|940|894|900/900|510|647|Actions, queue states, notices|Pass|Freezing the queue and the wordplay in About|
|[Lithuanian (lt_LT)](messages/lt_LT.csv)|940|894|900/900|549|665|Blocking, queues, playback|Pass|Transliacija for local playback|
|[Norwegian Bokmål (nb_NO)](messages/nb_NO.csv)|940|894|900/900|422|585|Sign-in, states, parallel transfers|Pass|Overføringsplass versus slot|
|[Dutch (nl_NL)](messages/nl_NL.csv)|940|894|900/900|487|627|Credentials, hold state, queue actions|Pass|Wachtwoordkluis and Vastgehouden|
|[Polish (pl_PL)](messages/pl_PL.csv)|940|894|900/900|463|610|Held, paused and frozen states|Pass|Loanwords for connections and streaming|
|[Portuguese (Brazil) (pt_BR)](messages/pt_BR.csv)|940|894|900/900|443|604|Settings, files, credentials|Pass|System credential store and short temporary labels|
|[Portuguese (Portugal) (pt_PT)](messages/pt_PT.csv)|940|894|900/900|513|637|Downloads, uploads, files, actions|Pass|Descarga versus transferência|
|[Russian (ru_RU)](messages/ru_RU.csv)|940|894|900/900|491|619|Playback, retries, conditions|Pass|Short streaming label|
|[Slovak (sk_SK)](messages/sk_SK.csv)|940|894|900/900|498|630|Queues, pause, buffering|Pass|Front and the distinction between cache and buffer|
|[Swedish (sv_SE)](messages/sv_SE.csv)|940|894|900/900|443|588|Files and folders, compounds, quota, security|Pass|Överföringskanal for parallel connections|
|[Tamil (ta_IN)](messages/ta_IN.csv)|940|894|900/900|474|621|Technical register, instructions, counters|Pass|Priority review of mixed-script suffixes and spacing|
|[Turkish (tr_TR)](messages/tr_TR.csv)|940|894|900/900|477|626|Actions, proxy, numbers|Pass|Vekil sunucu and percent sign placement|
|[Ukrainian (uk_UA)](messages/uk_UA.csv)|940|894|900/900|522|650|Playback, notices, states|Pass|Стримінг in short labels|
|[Vietnamese (vi_VN)](messages/vi_VN.csv)|940|894|900/900|450|606|Queue actions, streams, notices|Pass|Luồng and the queue freeze metaphor|
|[Simplified Chinese (zh_CN)](messages/zh_CN.csv)|940|894|900/900|191|464|Links, local deletion, permissions, routing|Pass|流式播放 versus 串流|
|[Traditional Chinese (Taiwan) (zh_TW)](messages/zh_TW.csv)|940|894|900/900|355|528|Files, history, accounts, regional settings|Pass|帳戶 versus 帳號 and the credential store label|

## Reading the records

The 31 UTF-8 CSV files contain 29,357 rows in total. The shared IDs follow the original Spanish catalog order. IDs 941 through 947 are additions. Use context and source to identify Qt messages. The files include the original and final English, the corresponding texts in the selected language, review status, final production callers under `src/ui` and the recorded second reading. An empty second-reading field means the message was outside the recorded selection. English coverage is described above. An initial apostrophe protects spreadsheet cells that might otherwise be interpreted as formulas.

## Decisions that affect meaning

- [Italian interface feedback](https://github.com/tonikelope/megabasterd/issues/836) from @bovirus prompted this review. In *Predefinita di sistema*, the adjective agrees with *lingua*. *Tema* describes the visual setting. Both notification options use *Visualizza*. *Esci quando tutti i trasferimenti terminano senza errori* keeps the requirement that every transfer succeed. *Download* and *Upload* are category names. Buttons use action verbs. The review also covered *account*, *Strumenti file* and *Registro debug*.
- The review included [#835](https://github.com/tonikelope/megabasterd/issues/835), [#818](https://github.com/tonikelope/megabasterd/issues/818), [#834](https://github.com/tonikelope/megabasterd/pull/834) and [#819](https://github.com/tonikelope/megabasterd/pull/819). The Chinese and Portuguese regional variants were reviewed separately. The About dialog retained its layout and identity.
- Removing history entries differs from deleting files. Switching mailboxes differs from changing pages. Hiding a key does not delete it. Reviewers checked link revocation, SID permissions, direct connections, deletion after verification, resets and exit conditions. The download test creates a public 256-byte file and attempts to delete it. The notice describes the exposure without guaranteeing cleanup.

## External translations

[Commit 35f645a](https://github.com/tonikelope/megabasterd/commit/35f645a) added an opt-in local copy. Load a trusted Qt `.qm` file in Settings → General. Previews and `--translation` remain temporary by default. Saving a preview replaces the previous copy. Previewing a different file leaves the saved copy intact until you choose to replace it. Turning off persistence keeps the active preview for the rest of the session. Resetting it or choosing a built-in language ends the preview and removes the saved copy.

Standalone files can be up to 16 MiB and must match at least one application message. Startup verifies the saved copy against its recorded digest. The built-in language covers missing messages and takes over if the saved file fails validation. An invalid file explicitly supplied on the command line produces a startup error. The application does not download translations or export activation consent with profiles. Format checks cannot establish whether the wording is trustworthy.

## Automated checks during the audit

- Windows x64, Qt 6.10.1. All 30 translation catalogs compiled. Independent Qt extraction found 900 production keys, matching every catalog. The update target compares a temporary extraction without rewriting the reviewed files.
- [All 15 selected desktop tests passed](checks/desktop.txt), including the Spanish UI, profiles, automation, queue, streaming, proxies and tray. An earlier intermittent tray mouse simulation failure did not recur on retry. An outdated Spanish test expectation was corrected. File splitting stress was excluded from this audit run.
- [Startup and language switching](checks/startup.txt) passed in all 31 languages. The two nonzero exit codes are expected for missing and corrupt command-line inputs. Tests also covered replacement, removal, recovery, profile isolation, and rejection of unrelated, altered or oversized files.
- [Seven deliberate regressions](checks/regressions.txt) in Italian were caught, including loss of a success condition, identical opposite actions, a missing extension and a missing number. These checks do not replace editorial review or automatically rewrite text.

## Visual checks

The [layout measurements](checks/layout.csv) cover 11 real views per language at 1100 × 720 and 700 × 530 at 100% zoom, and 1050 × 795 at 150%. The final 1,023 renders reported no clipping or overflow in measured controls. Controls with reproducible issues were adjusted and affected cases rerun, including Bulgarian, Greek and Scottish Gaelic.

Direct visual inspection used samples, especially Italian, regional variants and flagged controls. It did not cover every screenshot, dialog, tooltip or data combination. The detector cannot rule out every overlap. This audit run covered Windows. Release packaging and its platform checks are separate.

[Italian](screenshots/it_IT.png) / [Spanish](screenshots/es.png) / [Portuguese (Brazil)](screenshots/pt_BR.png) / [Portuguese (Portugal)](screenshots/pt_PT.png) / [Simplified Chinese](screenshots/zh_CN.png) / [Traditional Chinese](screenshots/zh_TW.png) / [Japanese](screenshots/ja_JP.png)
