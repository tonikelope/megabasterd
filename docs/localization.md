# Desktop localization

English messages live in the QML and C++ under `src/ui`. Built-in translations are UTF-8 Qt Linguist catalogs under `src/ui/i18n`. The English fallback has no separate TS file. Each message is identified by its exact context and source. Line numbers and the order of the messages differ across languages.

## Making a change

1. Read the control and the code it calls. Check whether a label describes an action, a state or a setting. Read every caller of a shared message. Give different actions separate messages, as with changing mailboxes and changing pages.
2. Run `cmake --build <build> --target update_translations`. This compares the catalogs against a fresh Qt extraction in a temporary directory. It reports differences and never writes to the reviewed catalogs. The regular build only compiles them. For a separate editable reference, run `lupdate src/ui -extensions qml,cpp,hpp,mm -no-obsolete -locations relative -ts <scratch>/source.ts` and disregard test-only callers in desktop_smoke.cpp.
3. Edit each affected context explicitly. Carry an old translation across a source edit only after checking the new meaning. Keep unrelated entries intact. Never infer a translation from a similar source, copy one regional variant across another or regenerate the reviewed catalog in place. Keep a clean Git checkpoint and inspect the diff.
4. Preserve numbered arguments, units, technical names, literal paths, keyboard shortcuts and line breaks. A count may be zero or one. Use the language's plural forms or a neutral label before a variable count. A numbered position list can contain ranges. Keep sentences short and put the action first where local usage allows it.
5. Have a second reader check edits and safety-sensitive messages. In particular, verify negations, who receives data, when cleanup occurs, what survives a reset, and whether a failure prevents an automatic action. Review informal wording, regional conventions and uncertain terms with native speakers.
6. Build `mb2_desktop_smoke` with desktop tests enabled. Run `ctest --test-dir <build> -R "desktop[.](catalogs|translation_profile|profile_backup|smoke|i18n|tray)" --output-on-failure`. For a quick comparison use `python tests/desktop/catalogs.py --lupdate <path-to-Qt6-lupdate>`. Without Qt, the Python check only compares catalogs and validates their contents. Review candidates manually. The checker never substitutes text.
7. Test a [trusted translation preview](desktop-build.md#preview-a-translation). Run the staged desktop executable with `--check-startup <locale>` to test startup, live switching, fallback, preview and reset. Set `MB2_STARTUP_CAPTURE` to an absolute PNG filename to capture the test window.
8. For visual review run `mb2_desktop_smoke --layout <absolute-path-to-Main.qml> <absolute-path-to-qm-or-en> <output-directory>` with the desktop Qt runtime. Use a separate output directory per language. The test renders eleven views at normal and compact sizes and at 150% zoom. Examine the PNGs and `layout.tsv` for clipped labels, unintended elision and overlapping items. A clean measurement cannot verify a tooltip's meaning or a dialog that was never opened.

## English and shared meanings

Use sentence case and direct verbs for commands. Use neutral status messages and actionable errors. A failed operation may already have changed remote data. Preserve any instruction to refresh or inspect both folders before retrying.

- An account is a MEGA identity. A session grants access. The system credential store holds credentials. A cached listing may be stale. Copying a public link to the clipboard can disclose a decryption key. Revoking permission to send a SID cannot undo an earlier disclosure. Using a link without an account makes no general privacy guarantee.
- Download and upload are opposite transfer directions. Pause and resume preserve progress. Stop ends an operation, cancel abandons a request, retry repeats an attempt and restart can begin again from the start. A held queue entry, a paused transfer and a frozen new job are distinct. A connection slot is a worker, a chunk or block is data and a part is a numbered file.
- Clear a log, remove a local record, delete a file or permanently empty a cloud drive and its Rubbish Bin. A folder can be local or remote. Splitting, merging and verifying files each have distinct cleanup conditions. A successful merge alone does not establish that the integrity check passed.
- A streaming buffer contains data. Proxy routing, direct connections and quota waits have different rules. Active routes count routed download jobs and streaming sessions. Blocking a proxy is unrelated to processing a data block. The download test attempts to delete its public test file.
- Settings include appearance and the light or dark theme. The system default language can differ from the system theme. File tools split and merge files. The debug log records diagnostic events. A queue completion notification and automatic exit on success have different conditions.

## Locale guides

The terms below are examples for the stated contexts. Allow normal inflection, agreement and idiomatic order. Follow the active catalog for the precise wording of a control. A short action and explanatory help can use different forms.

[af_ZA](#af_za) / [bg_BG](#bg_bg) / [ca_ES](#ca_es) / [cs_CZ](#cs_cz) / [da_DK](#da_dk) / [de_DE](#de_de) / [el_GR](#el_gr) / [es](#es) / [fi_FI](#fi_fi) / [fr_FR](#fr_fr) / [gd_GB](#gd_gb) / [gl_ES](#gl_es) / [hu_HU](#hu_hu) / [it_IT](#it_it) / [ja_JP](#ja_jp) / [lt_LT](#lt_lt) / [nb_NO](#nb_no) / [nl_NL](#nl_nl) / [pl_PL](#pl_pl) / [pt_BR](#pt_br) / [pt_PT](#pt_pt) / [ru_RU](#ru_ru) / [sk_SK](#sk_sk) / [sv_SE](#sv_se) / [ta_IN](#ta_in) / [tr_TR](#tr_tr) / [uk_UA](#uk_ua) / [vi_VN](#vi_vn) / [zh_CN](#zh_cn) / [zh_TW](#zh_tw)

<a id="af_za"></a>

### Afrikaans (af_ZA)

Use short imperative labels, jy and jou for instructions, impersonal errors (Kon nie … nie) and standard compound nouns. Preserve split verbs in instructions such as Voer … in, Trek … terug and Maak … oop. Use a typographic apostrophe for ’n.

- Rekening / Meld aan / Meld af. Sessie / kas / knipbord / aanmeldbesonderhede / wagwoordkluis.
- Laai af / Laai op, aflaai / oplaai / oordrag / waglys. Hervat / Onderbreek tydelik / Stop / Kanselleer / Probeer weer / Begin van voor af. Keep Teruggehou, Tydelik onderbreek and Gevries distinct.
- Maak skoon clears a log. Verwyder removes a local entry. Vee uit deletes a file. Vouer / wolkskyf / asblik.
- Oordragkanaal for a slot, blok for downloaded data, deel for a file segment. Verdeel / Voeg saam.
- Stroming / buffer / instaanbediener / roetering / kwota. Blokkering denotes a proxy restriction.
- Instellings / Tema / Stelseltema / Stelseltaal / Ontfoutingslog / Lêernutsgoed.

<a id="bg_bg"></a>

### Bulgarian (bg_BG)

Use verbal nouns for controls and polite plural instructions. Distinguish application profiles from cloud accounts. Use different labels for transfers, file links and network connections.

| English | Preferred term |
|---|---|
| Account | акаунт |
| Download | изтегляне |
| Upload | качване |
| Transfer | трансфер |
| Queue | опашка |
| Resume | Възобновяване |
| Pause | Пауза |
| Stop | Спиране |
| Cancel | Отказ |
| Clear | Изчистване |
| Remove | Премахване |
| Delete | Изтриване |
| Retry | Повторен опит |
| Restart | Повторно стартиране |
| Hold | Задържане |
| Freeze | Замразяване |
| Slot | слот |
| Chunk | фрагмент |
| Block | блок |
| Part | част |
| Split | Разделяне |
| Merge | Обединяване |
| Folder | папка |
| Cloud Drive | облачно хранилище |
| Rubbish Bin | кошче |
| Clipboard | клипборд |
| Cache | кеш |
| Session | сесия |
| Credentials | данни за вход |
| Vault | хранилище за данни за вход |
| Streaming | стрийминг |
| Buffer | буфер |
| Proxy | прокси сървър |
| Routing | маршрутизиране |
| Quota | квота |
| Settings | Настройки |
| Appearance | Външен вид |
| Theme | тема |
| System default | Език на системата |
| Debug log | Диагностичен дневник |
| File tools | Инструменти за файлове |

<a id="ca_es"></a>

### Catalan (ca_ES)

Use tu and singular imperatives for actions (Tria, Desa, Reprèn), impersonal status messages (S’està…, No s’ha pogut…) and sentence case. Use Catalan apostrophes, contractions and accents. Use idiomatic alternatives when a word would require a geminated l.

- Compte / Inicia la sessió / Tanca la sessió. Sessió / memòria cau / porta-retalls / credencials / magatzem de credencials.
- Baixa / Puja, baixada / pujada / transferència / cua. Reprèn / Pausa / Atura / Torna-ho a provar / Reinicia. Distinguish Retinguda, En pausa, Congelada and Interrompuda. Torna enrere for backing out of a prompt, Deixa-ho for a shared cancel action, Abandona for a transfer.
- Buida a log, Treu a list entry, Suprimeix a file, Esborra saved data. Fitxer / carpeta / unitat al núvol / paperera.
- Slot for a worker, bloc for downloaded data, part for a file segment. Divideix / Uneix.
- Reproducció en continu / memòria intermèdia / servidor intermediari / encaminament / quota. Shorten to servidor in proxy-specific controls. Bloqueig denotes a proxy restriction.
- Configuració / Tema / Del sistema (theme) / Idioma del sistema (language) / Registre de depuració / Eines de fitxers.

<a id="cs_cz"></a>

### Czech (cs_CZ)

Use infinitives for controls, polite plurals for instructions and neutral status forms. Preserve the difference between removing a reference and deleting data.

| English | Preferred term |
|---|---|
| Account | účet |
| Download | stahování |
| Upload | nahrávání |
| Transfer | přenos |
| Queue | fronta |
| Resume | Pokračovat |
| Pause | Pozastavit |
| Stop | Zastavit |
| Cancel | Zrušit |
| Clear | Vymazat |
| Remove | Odebrat |
| Delete | Smazat |
| Retry | Zkusit znovu |
| Restart | Spustit znovu |
| Hold | Pozdržet |
| Freeze | Zmrazit |
| Slot | slot |
| Chunk | úsek |
| Block | blok |
| Part | část |
| Split | Rozdělit |
| Merge | Sloučit |
| Folder | složka |
| Cloud Drive | cloudový disk |
| Rubbish Bin | koš |
| Clipboard | schránka |
| Cache | mezipaměť |
| Session | relace |
| Credentials | přihlašovací údaje |
| Vault | úložiště přihlašovacích údajů |
| Streaming | streamování |
| Buffer | vyrovnávací paměť |
| Proxy | proxy server |
| Routing | směrování |
| Quota | kvóta |
| Settings | Nastavení |
| Appearance | Vzhled |
| Theme | motiv |
| System default | Výchozí jazyk systému |
| Debug log | Protokol ladění |
| File tools | Nástroje pro práci se soubory |

<a id="da_dk"></a>

### Danish (da_DK)

Use Danish imperatives, direct du instructions and consistent accented controls such as Kopiér and Importér. Keep download and upload as standard nouns with hent for fetching files.

| English | Preferred term |
|---|---|
| Account | konto |
| Download | download |
| Upload | upload |
| Transfer | overførsel |
| Queue | kø |
| Resume | Genoptag |
| Pause | Sæt på pause |
| Stop | Stop |
| Cancel | Annuller |
| Clear | Ryd |
| Remove | Fjern |
| Delete | Slet |
| Retry | Prøv igen |
| Restart | Genstart |
| Hold | Tilbagehold |
| Freeze | Frys |
| Slot | slot |
| Chunk | filstykke |
| Block | blok |
| Part | del |
| Split | Opdel |
| Merge | Saml |
| Folder | mappe |
| Cloud Drive | drev i skyen |
| Rubbish Bin | papirkurv |
| Clipboard | udklipsholder |
| Cache | cache |
| Session | session |
| Credentials | loginoplysninger |
| Vault | lager til loginoplysninger |
| Streaming | streaming |
| Buffer | buffer |
| Proxy | proxy |
| Routing | routing |
| Quota | kvote |
| Settings | Indstillinger |
| Appearance | Udseende |
| Theme | tema |
| System default | Systemets standardsprog |
| Debug log | Fejlfindingslog |
| File tools | Filværktøjer |

<a id="de_de"></a>

### German (de_DE)

Use infinitives for actions, Sie in instructions and impersonal status messages. Capitalize nouns. Avoid translating software terms as banking, postal or retail concepts.

- Konto, Anmelden, Abmelden, Sitzung, Zugangsdaten, Anmeldedatenspeicher, Zwischenablage, Cache. Use Passwort consistently.
- Download / Upload, Herunterladen / Hochladen, Übertragung, Warteschlange, Fortsetzen / Pausieren / Stoppen / Abbrechen. Erneut versuchen retries, Neu starten starts over. Zurückgehalten is held, Eingefroren is frozen.
- Leeren for a log, Auswahl aufheben to deselect, Entfernen for lists and Löschen for files. Ordner, Cloud-Speicher, Papierkorb. Öffentlichen Link widerrufen ends access.
- Slot for a worker, Verbindung for a connection, Block for a chunk, Teil for a file part. Aufteilen / Zusammenfügen.
- Streaming, Puffer, Proxy / Proxys, Routing, Route, Kontingent. Sperre for a blocked proxy.
- Einstellungen, Erscheinungsbild, Farbschema, Systemstandard, Debug-Protokoll, Dateiwerkzeuge.

<a id="el_gr"></a>

### Greek (el_GR)

Use concise noun phrases in commands and settings, polite plural for instructions and impersonal error wording. Keep σύνδεσμος for a URL and σύνδεση for a connection or sign-in. Use the Greek question mark in confirmations.

- Account λογαριασμός, session συνεδρία, credentials διαπιστευτήρια, vault χώρος αποθήκευσης διαπιστευτηρίων, sign in σύνδεση, sign out αποσύνδεση, clear session διαγραφή συνεδρίας, remove from device αφαίρεση από τη συσκευή, empty account άδειασμα λογαριασμού, permanently delete οριστική διαγραφή, revoke ανάκληση.
- Download λήψη, upload μεταφόρτωση, transfer μεταφορά, queue ουρά, resume συνέχιση, pause παύση, stop διακοπή, cancel ακύρωση, clear εκκαθάριση, retry νέα προσπάθεια, restart επανεκκίνηση, hold αναμονή, freeze πάγωμα.
- Chunk or block μπλοκ δεδομένων, numbered part τμήμα, split διαχωρισμός, merge συγχώνευση, folder φάκελος, cloud drive μονάδα cloud, Rubbish Bin Κάδος απορριμμάτων, clipboard πρόχειρο, cache προσωρινή μνήμη.
- Slot θέση μεταφοράς, streaming ροή, buffer μνήμη προφόρτωσης, proxy διακομιστής μεσολάβησης or διακομιστής within the proxy page, routing δρομολόγηση, quota όριο μεταφοράς, block a proxy αποκλεισμός.
- Settings ρυθμίσεις, appearance εμφάνιση, system default προεπιλογή συστήματος, debug log καταγραφή αποσφαλμάτωσης, file tools εργαλεία αρχείων.

<a id="es"></a>

### Spanish (es)

Follow the existing Spanish desktop UI. Use infinitives for actions, tú for instructions and neutral impersonal errors. Use sentence case, paired punctuation and Spanish quotation marks for named actions.

- Cuenta / Iniciar sesión / Cerrar sesión. Sesión / caché / portapapeles / credenciales / almacén de credenciales.
- Descargar / subir for actions, descarga / subida / transferencia / cola for nouns. Reanudar / Pausar / Detener / Cancelar / Reintentar / Reiniciar. Keep Retenida (queue), En pausa and Congelada distinct.
- Limpiar a log, Quitar a list item or local account, Eliminar a remote file, Borrar temporary data. Carpeta / unidad en la nube / papelera.
- Slot for a worker, bloque for downloaded data, parte for a split file. Dividir / Unir.
- Streaming / búfer / proxy / Descargas con proxy / cuota. Use ruta de conexión for current routing and bloqueo for temporarily excluding a proxy.
- Ajustes / Tema / Del sistema (theme) / Idioma del sistema (language) / Registro de depuración / Dividir y unir (file tools).

<a id="fi_fi"></a>

### Finnish (fi_FI)

Use direct singular imperatives for actions and neutral passive constructions for progress or failure. Keep compound words together, distinguish sending from downloading and use a space before a percent sign.

- Account tili, session istunto, credentials tunnistetiedot, vault tunnistetietosäilö, sign in kirjaudu sisään, sign out kirjaudu ulos, clear session poista istunto, remove from device poista laitteelta, empty account tyhjennä tili, permanently delete poista pysyvästi, revoke a link poista käytöstä, revoke permission peru lupa.
- Download lataus, upload lähetys, transfer siirto, queue jono, resume jatka, pause aseta tauolle, stop pysäytä, cancel peruuta, clear tyhjennä, retry yritä uudelleen, restart transfer aloita uudelleen, restart app käynnistä uudelleen, hold pidossa, freeze jäädytä.
- Chunk or block lohko, numbered part osa, split jaa osiin, merge yhdistä, folder kansio, cloud drive pilviasema, Rubbish Bin roskakori, clipboard leikepöytä, cache välimuisti.
- Slot siirtopaikka, streaming suoratoisto, buffer puskuri, proxy välityspalvelin, routing reititys or liikennettä välittävät for a live count, quota kiintiö, block a proxy estä.
- Settings asetukset, appearance ulkoasu, system default järjestelmän oletus, debug log virheenkorjausloki, file tools tiedostotyökalut.

<a id="fr_fr"></a>

### French (fr_FR)

Use infinitive labels, vous for instructions, noun phrases for progress and impersonal errors (Impossible de…). Keep accents, curly apostrophes, French quotation marks and nonbreaking spaces before question marks and percent signs.

- Compte / Se connecter / Se déconnecter. Session / cache / presse-papiers / identifiants / trousseau du système.
- Télécharger / Envoyer, téléchargement / envoi / transfert / file d’attente. Reprendre / Pause / Arrêter / Annuler / Réessayer / Recommencer. Distinguish Suspendu, En pause and Gelé.
- Vider a log, Retirer an entry, Supprimer a file. Dossier / espace cloud / corbeille.
- Slot for a worker, bloc for downloaded data, partie for a file segment. Fractionner / Fusionner.
- Streaming / mémoire tampon / proxy (proxys) / routage / quota. Blocage refers to a proxy restriction.
- Paramètres / Thème / Du système (theme) / Langue du système (language) / Journal de débogage / Outils pour fichiers.

<a id="gd_gb"></a>

### Scottish Gaelic (gd_GB)

Use direct singular commands in buttons. Follow existing Gaelic curly apostrophes, accented vowels and consistent verbal nouns in ongoing states. Reserve clàraich for signing in or recording and dèan lethbhreac for copying.

- Account cunntas, session seisean, credentials dàta dearbhaidh, vault stòr dàta dearbhaidh, sign in clàraich a-steach, sign out clàraich a-mach, clear session thoir air falbh an seisean, remove from device thoir air falbh on uidheam, empty account falamhaich an cunntas, permanently delete sguab às gu buan, revoke cùl-ghairm.
- Download luchdadh a-nuas, upload luchdadh suas, transfer tar-chur, queue ciudha, resume lean air adhart, pause cuir air stad, stop stad, cancel sguir dheth, clear falamhaich or glan, retry feuch ris a-rithist, restart tòisich às ùr, hold cùm air ais, freeze reòth.
- Chunk or block bloc, numbered part pàirt, split roinn, merge cuir ri chèile, folder pasgan, cloud drive draibh neòil, Rubbish Bin sgudal, clipboard stòr-bhòrd, cache tasgadan.
- Slot sliotan in the plural, streaming sruthadh, buffer bufair, proxy progsaidh, route slighe, quota cuòta, block a proxy bac.
- Settings roghainnean, appearance coltas, system default bun-roghainn an t-siostaim, debug log log dì-bhugachaidh, file tools innealan fhaidhlichean.

<a id="gl_es"></a>

### Galician (gl_ES)

Use infinitives for actions, ti for instructions (Escolle, Comproba, Téntao de novo), impersonal errors (Non se puido…) and gerunds for operations in progress. Match the article to o contrasinal, a ligazón, a conta, o cartafol and a transferencia. Use Gardar for saving.

- Conta / Iniciar sesión / Pechar sesión. Sesión / caché / portapapeis / credenciais / almacén de credenciais.
- Descargar / Subir, descarga / subida / transferencia / cola. Retomar / Pausar / Deter / Cancelar / Tentar de novo / Reiniciar. Keep Retida, En pausa and Conxelada distinct.
- Limpar the log, Retirar a local entry, Eliminar a file or Borrar saved data. Ficheiro / cartafol / unidade na nube / lixo.
- Slot for a worker, bloque for downloaded data, parte for a file segment. Dividir / Unir.
- Reprodución en continuo / búfer / proxy / roteamento / cota. Use bloqueo for temporarily excluding a proxy.
- Axustes / Tema / Do sistema (theme) / Idioma do sistema (language) / Rexistro de depuración / Ferramentas de ficheiros.

<a id="hu_hu"></a>

### Hungarian (hu_HU)

Use formal singular address and compact action nouns on controls. Keep the singular after quantities and avoid adding case endings to unpredictable placeholder values.

| English | Preferred term |
|---|---|
| Account | fiók |
| Download | letöltés |
| Upload | feltöltés |
| Transfer | átvitel |
| Queue | várólista |
| Resume | Folytatás |
| Pause | Szünet |
| Stop | Leállítás |
| Cancel | Mégse |
| Clear | Kiürítés |
| Remove | Eltávolítás |
| Delete | Törlés |
| Retry | Újrapróbálkozás |
| Restart | Újraindítás |
| Hold | Visszatartás |
| Freeze | Befagyasztás |
| Slot | szál |
| Chunk | darab |
| Block | blokk |
| Part | rész |
| Split | Darabolás |
| Merge | Egyesítés |
| Folder | mappa |
| Cloud Drive | felhőtárhely |
| Rubbish Bin | Lomtár |
| Clipboard | vágólap |
| Cache | gyorsítótár |
| Session | munkamenet |
| Credentials | hitelesítő adatok |
| Vault | hitelesítőadat-tároló |
| Streaming | streamelés |
| Buffer | puffer |
| Proxy | proxy |
| Routing | útválasztás |
| Quota | adatátviteli keret |
| Settings | Beállítások |
| Appearance | Megjelenés |
| Theme | téma |
| System default | A rendszer alapértelmezett nyelve |
| Debug log | Hibakeresési napló |
| File tools | Fájleszközök |

<a id="it_it"></a>

### Italian (it_IT)

Use the second-person singular imperative for actions (Scegli, Riprendi, Verifica), infinitives for concise confirmation questions and impersonal sentences for errors (Impossibile…). Prefer sentence case and natural Italian syntax. Keep articles in complete sentences, but omit them when unambiguous in short labels. Uninflected loanwords include account, file, link, download, upload, proxy and slot. Use articles in sentences (il download, gli upload). Use an ellipsis for pending operations.

- Account / sign in / sign out / credential vault → account / Accedi / Disconnetti / archivio delle credenziali. Session / cache / clipboard → sessione / cache / appunti.
- Download / upload / transfer / queue → download / upload / trasferimento / coda. Use Scarica and Carica for actions, caricamento for loading content. Distinguish In pausa, Sospeso and Congelato. Resume / pause / stop / cancel → Riprendi / Pausa / Interrompi / Annulla. Retry / restart → Riprova / Riavvia.
- Clear / remove / delete → Svuota for a log, Deseleziona tutto for selection, Rimuovi for local records and Elimina for files. Folder / cloud drive / Rubbish Bin → cartella / unità cloud / cestino.
- Slot / chunk or block / part / split / merge → slot / blocco di dati / parte / Dividi / Unisci. Distinguish a blocked proxy from a downloaded block.
- Streaming / buffer / proxy / routing / quota → streaming / buffer / proxy / instradamento / quota. Preserve the difference between direct and relayed transfers.
- Settings / appearance / system default / debug log / file tools → Impostazioni / Tema / Predefinita di sistema (lingua) / Registro debug / Strumenti file. Use Visualizza in settings, tray and matching actions.

<a id="ja_jp"></a>

### Japanese (ja_JP)

Use compact action labels and です/ます for help, confirmations and errors. Keep Japanese punctuation, distinguish actions from states, and use spaces with Latin names and standalone numbers.

- Account アカウント, session セッション, credentials 資格情報, vault 資格情報ストア, sign in ログイン, sign out ログアウト, clear a session セッションを削除, remove from device このデバイスから削除, empty account アカウントを空にする, permanently delete 完全に削除, revoke a link 無効化, revoke permission 許可を取り消す.
- Download ダウンロード, upload アップロード, transfer 転送, queue キュー, resume 再開, pause 一時停止, stop 停止, cancel キャンセル, clear 消去, retry 再試行, restart a transfer やり直す, restart an app 再起動, hold 保留, freeze 凍結.
- Chunk or block データブロック, numbered part 分割ファイル, split 分割, merge 結合, folder フォルダー, cloud drive クラウドドライブ, Rubbish Bin ごみ箱, clipboard クリップボード, cache キャッシュ.
- Slot スロット, streaming ストリーミング, buffer バッファ, proxy プロキシ, routing 経路 or 通信中 for the active count, quota 転送枠, block a proxy ブロック.
- Settings 設定, appearance 外観, system default システムの既定値, debug log デバッグログ, file tools ファイル操作.

<a id="lt_lt"></a>

### Lithuanian (lt_LT)

Use infinitives for controls, polite imperatives for directions and count labels for numbers that require Lithuanian inflection. Distinguish cancellation of a dialog from cancellation of ongoing work.

| English | Preferred term |
|---|---|
| Account | paskyra |
| Download | atsisiuntimas |
| Upload | įkėlimas |
| Transfer | perdavimas |
| Queue | eilė |
| Resume | Tęsti |
| Pause | Pristabdyti |
| Stop | Stabdyti |
| Cancel | Atsisakyti |
| Clear | Išvalyti |
| Remove | Pašalinti |
| Delete | Ištrinti |
| Retry | Bandyti dar kartą |
| Restart | Pradėti iš naujo |
| Hold | Sulaikyti |
| Freeze | Blokuoti |
| Slot | srautas |
| Chunk | fragmentas |
| Block | blokas |
| Part | dalis |
| Split | Skaidyti |
| Merge | Sujungti |
| Folder | aplankas |
| Cloud Drive | debesijos diskas |
| Rubbish Bin | šiukšlinė |
| Clipboard | iškarpinė |
| Cache | podėlis |
| Session | seansas |
| Credentials | prisijungimo duomenys |
| Vault | prisijungimo duomenų saugykla |
| Streaming | transliacija |
| Buffer | buferis |
| Proxy | tarpinis serveris |
| Routing | maršruto parinkimas |
| Quota | kvota |
| Settings | Nuostatos |
| Appearance | Išvaizda |
| Theme | tema |
| System default | Numatytoji sistemos kalba |
| Debug log | Derinimo žurnalas |
| File tools | Failų įrankiai |

<a id="nb_no"></a>

### Norwegian Bokmål (nb_NO)

Use Bokmål imperatives for controls, du for prompts, Norwegian compounds and short impersonal failure notices. Retain the term proxy across network screens.

| English | Preferred term |
|---|---|
| Account | konto |
| Download | nedlasting |
| Upload | opplasting |
| Transfer | overføring |
| Queue | kø |
| Resume | Gjenoppta |
| Pause | Sett på pause |
| Stop | Stopp |
| Cancel | Avbryt |
| Clear | Tøm |
| Remove | Fjern |
| Delete | Slett |
| Retry | Prøv igjen |
| Restart | Start på nytt |
| Hold | Sett på vent |
| Freeze | Frys |
| Slot | overføringsplass |
| Chunk | filsegment |
| Block | blokk |
| Part | del |
| Split | Del opp |
| Merge | Slå sammen |
| Folder | mappe |
| Cloud Drive | skylagring |
| Rubbish Bin | papirkurv |
| Clipboard | utklippstavle |
| Cache | hurtigbuffer |
| Session | økt |
| Credentials | påloggingsinformasjon |
| Vault | lager for påloggingsinformasjon |
| Streaming | strømming |
| Buffer | buffer |
| Proxy | proxy |
| Routing | ruting |
| Quota | kvote |
| Settings | Innstillinger |
| Appearance | Utseende |
| Theme | tema |
| System default | Systemets standardspråk |
| Debug log | Feilsøkingslogg |
| File tools | Filverktøy |

<a id="nl_nl"></a>

### Dutch (nl_NL)

Use infinitive labels with verb last, je in instructions, short impersonal errors (Kan … niet…) and sentence case. Write compounds together (downloadmap, proxylijst, uploadwachtrij). Keep proxy’s as the plural. Use account for an online account.

- Account / Aanmelden / Afmelden. Sessie / cache / klembord / aanmeldgegevens / wachtwoordkluis.
- Downloaden / Uploaden, download / upload / overdracht / wachtrij. Hervatten / Pauzeren / Stoppen / Annuleren / Opnieuw proberen / Opnieuw starten. Keep Vastgehouden, Gepauzeerd and Bevroren distinct. Alles vrijgeven releases frozen tasks.
- Wissen clears a log. Van dit apparaat verwijderen removes locally. Definitief verwijderen deletes permanently. Map / cloudopslag / prullenbak.
- Slot for a worker, blok for downloaded data, deel for a file segment. Splitsen / Samenvoegen.
- Streaming / buffer / proxy / routering / quotum. Blokkering denotes a proxy restriction.
- Instellingen / Thema / Systeemthema / Systeemtaal / Debuglogboek / Splitsen en samenvoegen.

<a id="pl_pl"></a>

### Polish (pl_PL)

Use concise second-person imperatives, impersonal completion messages and labels before variable counts. In deletion prompts, scope and permanence distinguish the two senses of Usuń.

| English | Preferred term |
|---|---|
| Account | konto |
| Download | pobieranie |
| Upload | wysyłanie |
| Transfer | transfer |
| Queue | kolejka |
| Resume | Wznów |
| Pause | Wstrzymaj |
| Stop | Zatrzymaj |
| Cancel | Anuluj |
| Clear | Wyczyść |
| Remove | Usuń |
| Delete | Usuń |
| Retry | Ponów |
| Restart | Uruchom ponownie |
| Hold | pomiń w kolejce |
| Freeze | blokuj |
| Slot | slot |
| Chunk | fragment |
| Block | blok |
| Part | część |
| Split | Podziel |
| Merge | Scal |
| Folder | folder |
| Cloud Drive | dysk w chmurze |
| Rubbish Bin | kosz |
| Clipboard | schowek |
| Cache | pamięć podręczna |
| Session | sesja |
| Credentials | dane logowania |
| Vault | magazyn poświadczeń |
| Streaming | Streaming (odtwarzanie strumieniowe) |
| Buffer | bufor |
| Proxy | serwer proxy |
| Routing | trasowanie |
| Quota | limit transferu |
| Settings | Ustawienia |
| Appearance | Wygląd |
| Theme | motyw |
| System default | Domyślny język systemu |
| Debug log | Dziennik debugowania |
| File tools | Narzędzia do plików |

<a id="pt_br"></a>

### Brazilian Portuguese (pt_BR)

Use infinitives for actions, você forms for instructions, impersonal errors (Não foi possível…) and gerunds for operations in progress (Lendo, Enviando). Use Brazilian spelling, articles and vocabulary such as arquivo, pasta, aplicativo, tela, salvar and senha.

- Conta / Entrar / Sair da conta. Sessão / cache / área de transferência / credenciais / cofre de credenciais.
- Baixar / Enviar, download / upload / transferência / fila. Retomar / Pausar / Parar / Cancelar / Tentar novamente / Reiniciar. Keep Retida, Em pausa and Congelada distinct.
- Limpar a log, Remover a local entry, Excluir a file. Pasta / unidade na nuvem / lixeira.
- Slot for a worker, bloco for downloaded data, parte for a file segment. Dividir / Unir.
- Streaming / buffer / proxy / roteamento / cota. Bloqueio is a restriction on a proxy.
- Configurações / Tema / Do sistema (theme) / Padrão do sistema (language) / Registro de depuração / Ferramentas de arquivos.

<a id="pt_pt"></a>

### European Portuguese (pt_PT)

Use infinitives for actions, formal instructions without an explicit pronoun (Escolha, Introduza, Volte a abrir), impersonal errors (Não foi possível…) and a + infinitive for progress (A pesquisar, A descarregar). Use ficheiro, aplicação, utilizador, guardar, ligação, palavra-passe and e-mail.

- Conta / Iniciar sessão / Terminar sessão. Sessão / cache / área de transferência / credenciais / cofre de credenciais.
- Descarregar / Carregar, descarga / carregamento / transferência / fila. Keep transferência for the combined category. Retomar / Pausar / Parar / Cancelar / Tentar novamente / Reiniciar. Keep Retida, Em pausa and Congelada distinct.
- Limpar a log, Remover a local entry, Eliminar a file. Pasta / unidade na nuvem / lixo.
- Slot for a worker, bloco for downloaded data, parte for a file segment. Dividir / Unir.
- Streaming / buffer / proxy / encaminhamento / quota. Bloqueio denotes a proxy restriction.
- Definições / Tema / Do sistema (theme) / Idioma do sistema (language) / Registo de depuração / Ferramentas de ficheiros.

<a id="ru_ru"></a>

### Russian (ru_RU)

Use infinitives for actions, plural polite imperatives for instructions and impersonal error wording. Prefer a label before the count to avoid inflection errors with substituted numbers. Use feminine adjectives with тема and a separate word for each transfer direction.

| English | Preferred term |
|---|---|
| Account | аккаунт |
| Download | скачивание |
| Upload | загрузка |
| Transfer | передача |
| Queue | очередь |
| Resume | возобновить |
| Pause | пауза |
| Stop | остановить |
| Cancel | отмена |
| Clear | очистить |
| Remove | убрать из списка |
| Delete | удалить |
| Retry | повторить |
| Restart | начать заново |
| Hold | отложить |
| Freeze | заморозить |
| Slot | слот |
| Chunk | фрагмент |
| Block | блок данных / блокировка |
| Part | часть |
| Split | разделить |
| Merge | объединить |
| Folder | папка |
| Cloud Drive | облачный диск |
| Rubbish Bin | корзина |
| Clipboard | буфер обмена |
| Cache | кэш |
| Session | сеанс |
| Credentials | учётные данные |
| Vault | хранилище учётных данных |
| Streaming | стриминг |
| Buffer | буфер |
| Proxy | прокси |
| Routing | маршрутизация |
| Quota | квота |
| Settings | настройки |
| Appearance | тема |
| Theme | тема |
| System default | как в системе |
| Debug log | журнал отладки |
| File tools | работа с файлами |

<a id="sk_sk"></a>

### Slovak (sk_SK)

Use infinitives for controls and polite plural instructions. Keep local removal, permanent deletion and cancellation distinct, with explicit targets for destructive actions.

| English | Preferred term |
|---|---|
| Account | účet |
| Download | sťahovanie |
| Upload | nahrávanie |
| Transfer | prenos |
| Queue | front |
| Resume | Pokračovať |
| Pause | Pozastaviť |
| Stop | Zastaviť |
| Cancel | Zrušiť |
| Clear | Vymazať |
| Remove | Odstrániť |
| Delete | Vymazať |
| Retry | Skúsiť znova |
| Restart | Znova spustiť |
| Hold | Pozdržať |
| Freeze | Zmraziť |
| Slot | slot |
| Chunk | úsek |
| Block | blok |
| Part | časť |
| Split | Rozdeliť |
| Merge | Zlúčiť |
| Folder | priečinok |
| Cloud Drive | cloudový disk |
| Rubbish Bin | kôš |
| Clipboard | schránka |
| Cache | vyrovnávacia pamäť |
| Session | relácia |
| Credentials | prihlasovacie údaje |
| Vault | úložisko prihlasovacích údajov |
| Streaming | streamovanie |
| Buffer | vyrovnávacia pamäť |
| Proxy | proxy server |
| Routing | smerovanie |
| Quota | kvóta |
| Settings | Nastavenia |
| Appearance | Vzhľad |
| Theme | motív |
| System default | Predvolený jazyk systému |
| Debug log | Denník ladenia |
| File tools | Nástroje na prácu so súbormi |

<a id="sv_se"></a>

### Swedish (sv_SE)

Use imperatives for actions, du for instructions, sentence case and impersonal errors. Keep Swedish compounds intact. Distinguish an interrupted transfer from a user cancellation.

- Konto, Logga in / Logga ut, session, inloggningsuppgifter, systemets lagring för inloggningsuppgifter, urklipp, cache.
- Nedladdning / uppladdning, Ladda ned / Ladda upp, överföring, kö. Återuppta, Pausa, Stoppa, Avbryt, Försök igen, Starta om. Kvarhållen and Fryst are distinct.
- Rensa for history, Ta bort to remove a record, Radera for file deletion. Mapp, molnlagring, papperskorg, Återkalla for public links.
- Överföringskanal for slot, block for a data chunk, del for a file part. Dela upp / Slå ihop.
- Strömning, buffert, proxyserver, routning, anslutningsväg, kvot. Blockering describes a proxy restriction.
- Inställningar, Utseende, tema, Systemstandard, Felsökningslogg, Filverktyg.

<a id="ta_in"></a>

### Tamil (ta_IN)

Place action verbs last, with compact imperatives in button labels, polite instructions in confirmations and impersonal descriptions in status/error messages. Prefer Tamil words for local actions and familiar transliterations for protocol and networking terms.

- Account கணக்கு, session அமர்வு, credentials உள்நுழைவுத் தகவல்கள், vault உள்நுழைவுத் தகவல் களஞ்சியம், sign in உள்நுழை, sign out வெளியேறு, clear session அமர்வை நீக்கு, remove from device சாதனத்திலிருந்து அகற்று, empty account கணக்கைக் காலிசெய், permanently delete நிரந்தரமாக நீக்கு, revoke ரத்துசெய்.
- Download பதிவிறக்கம், upload பதிவேற்றம், transfer பரிமாற்றம், queue வரிசை, resume தொடர், pause இடைநிறுத்து, stop நிறுத்து, cancel ரத்துசெய், clear அழி, retry மீண்டும் முயல், restart மீண்டும் தொடங்கு, hold நிறுத்தி வை, freeze முடக்கு.
- Chunk or block தரவுத் தொகுதி, numbered part பகுதி, split பிரி, merge இணை, folder கோப்புறை, cloud drive மேக இயக்ககம், Rubbish Bin குப்பைத்தொட்டி, clipboard கிளிப்போர்டு, cache தற்காலிகச் சேமிப்பு.
- Slot ஸ்லாட், streaming ஸ்ட்ரீமிங், buffer இடையகம், proxy ப்ராக்ஸி, route இணைப்புப் பாதை, quota ஒதுக்கீடு, block a proxy தடு.
- Settings அமைப்புகள், appearance தோற்றம், system default கணினியின் இயல்புநிலை, debug log பிழைத்திருத்தப் பதிவு, file tools கோப்புக் கருவிகள்.

<a id="tr_tr"></a>

### Turkish (tr_TR)

Use concise sentence-case actions and polite instructions. Use impersonal result statements and avoid attaching inflected suffixes directly to unknown names, counts or times. Keep credentials and encryption distinct.

- Account hesap, session oturum, credentials kimlik bilgileri, vault kimlik bilgileri deposu, sign in oturum aç, sign out oturumu kapat, clear session oturumu sil, remove from device cihazdan kaldır, empty account hesabı boşalt, permanently delete kalıcı olarak sil, revoke iptal et.
- Download indirme, upload yükleme, transfer aktarım, queue kuyruk, resume devam ettir or sürdür, pause duraklat, stop durdur, cancel iptal, clear temizle, retry yeniden dene, restart yeniden başlat, hold beklet, freeze dondur.
- Chunk or block blok, numbered part parça, split böl, merge birleştir, folder klasör, cloud drive bulut sürücüsü, Rubbish Bin Çöp Kutusu, clipboard pano, cache önbellek.
- Slot bağlantı yuvası, streaming akış, buffer arabellek, proxy vekil sunucu, routing yönlendirme, quota kota, block a proxy engelle.
- Settings ayarlar, appearance görünüm, system default sistem varsayılanı, debug log hata ayıklama günlüğü, file tools dosya araçları.

<a id="uk_ua"></a>

### Ukrainian (uk_UA)

Use infinitives for controls and polite plural instructions. Prefer impersonal status forms ending in -но or -то. Use передавання for the process and передача for a queued item. Reserve вилучити for removing list entries and видалити for deletion.

| English | Preferred term |
|---|---|
| Account | обліковий запис |
| Download | завантаження |
| Upload | вивантаження |
| Transfer | передача |
| Queue | черга |
| Resume | відновити |
| Pause | призупинити |
| Stop | зупинити |
| Cancel | скасувати |
| Clear | очистити |
| Remove | вилучити |
| Delete | видалити |
| Retry | повторити |
| Restart | почати спочатку |
| Hold | відкласти |
| Freeze | заморозити |
| Slot | слот |
| Chunk | фрагмент |
| Block | блок даних / блокування |
| Part | частина |
| Split | розділити |
| Merge | об’єднати |
| Folder | папка |
| Cloud Drive | хмарний диск |
| Rubbish Bin | кошик |
| Clipboard | буфер обміну |
| Cache | кеш |
| Session | сеанс |
| Credentials | облікові дані |
| Vault | сховище облікових даних |
| Streaming | стримінг |
| Buffer | буфер |
| Proxy | проксі |
| Routing | маршрутизація |
| Quota | квота |
| Settings | налаштування |
| Appearance | тема |
| Theme | тема |
| System default | як у системі |
| Debug log | журнал налагодження |
| File tools | робота з файлами |

<a id="vi_vn"></a>

### Vietnamese (vi_VN)

Use sentence case and direct verb-first actions. Đang marks an ongoing operation, Đã a completed operation. Prefer tệp and thư mục throughout. Use bạn sparingly in warnings, and hãy for a next step.

- Account tài khoản, session phiên, credentials thông tin xác thực, vault kho thông tin xác thực, sign in đăng nhập, sign out đăng xuất, clear session xóa phiên, remove from device xóa khỏi thiết bị, empty account xóa toàn bộ nội dung tài khoản, permanently delete xóa vĩnh viễn, revoke thu hồi.
- Download tải xuống, upload tải lên, transfer lượt truyền, queue hàng đợi, resume tiếp tục, pause tạm dừng, stop dừng, cancel hủy, clear xóa or dọn for a list, retry thử lại, restart a transfer tải lại từ đầu, restart an app khởi động lại, hold tạm giữ, freeze đóng băng.
- Chunk or block khối dữ liệu, numbered part phần, split chia, merge ghép, folder thư mục, cloud drive ổ đĩa đám mây, Rubbish Bin thùng rác, clipboard bộ nhớ tạm, cache bộ nhớ đệm.
- Slot luồng, streaming phát trực tuyến, buffer bộ đệm, proxy proxy, routing định tuyến, quota hạn mức, block a proxy chặn proxy.
- Settings cài đặt, appearance giao diện, system default mặc định của hệ thống, debug log nhật ký gỡ lỗi, file tools công cụ xử lý tệp.

<a id="zh_cn"></a>

### Simplified Chinese (zh_CN)

Use Mainland software vocabulary and concise verb-first labels. Keep nouns for settings and distinguish available actions from the result of an action. Omit pronouns where possible, use 您 in warnings, write Chinese sentence punctuation, and separate Latin names or standalone numbers from Chinese. Keep the product names and keyboard shortcuts intact.

- Accounts and security. Account 账户, session 会话, credentials 凭据, vault 凭据库, sign in 登录, sign out 退出登录, clear a session 清除会话, remove from device 从此设备移除, empty account 清空账户, permanently delete 永久删除, revoke 撤销.
- Transfers. Download 下载, upload 上传, transfer 传输, queue 队列, resume 继续, pause 暂停, stop 停止, cancel 取消, clear 清除, retry 重试, restart a transfer 重新开始, restart an app 重启, hold 暂缓, freeze 冻结.
- Files. Chunk or block 数据块, numbered part 分卷, split 拆分, merge 合并, folder 文件夹, cloud drive 云盘, Rubbish Bin 回收站, clipboard 剪贴板, cache 缓存.
- Network. Slot 下载通道 or 连接数 for a count, streaming 串流, buffer 缓冲区, proxy 代理, routing 路由, quota 配额, block a proxy 阻止代理.
- UI. Settings 设置, appearance 外观 in general, theme 主题 for the light/dark selector, system default 系统默认, debug log 调试日志, file tools 文件工具.

<a id="zh_tw"></a>

### Traditional Chinese, Taiwan (zh_TW)

Use Taiwan software vocabulary and verb-first actions. Prefer 您 for warnings, 請 for instructions and concise labels without pronouns. Use 「」 and Chinese punctuation. Use 設定檔 for saved profiles, 套用 for applying them, 存取 for access, 逾時 for timeout, 系統匣 for tray, 收件匣 for inbox and 即時 for live views. Keep English product names intact.

- Accounts and security. Account 帳號, session 工作階段, credentials 認證資訊, vault 認證存放區, sign in 登入, sign out 登出, revoke 撤銷, undo 復原, permanently delete 永久刪除.
- Transfers. Download 下載, upload 上傳, transfer 傳輸, queue 佇列, resume 繼續, pause 暫停, stop 停止, cancel 取消, clear 清除, remove 移除, delete 刪除, retry 重試, restart a transfer 重新開始, restart the app 重新啟動, hold 暫緩, freeze 凍結.
- Files. Chunk or block 資料區塊, numbered part 分割檔, split 分割, merge 合併, folder 資料夾, cloud drive 雲端硬碟, Rubbish Bin 資源回收筒, clipboard 剪貼簿, cache 快取.
- Network. Slot 下載連線, streaming 串流, buffer 緩衝區, proxy 代理伺服器, routing 路由, quota 額度, block a proxy 封鎖代理伺服器, port 連接埠.
- UI. Settings 設定, appearance 外觀 in general, theme 佈景主題 for the light/dark selector, system default 系統預設, debug log 偵錯記錄檔, file tools 檔案工具.
