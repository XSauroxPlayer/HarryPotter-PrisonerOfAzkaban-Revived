# Harry Potter e il Prigioniero di Azkaban Revived

*[Read in English](README.md)*

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/xsauroxplayer)

![L'Espresso per Hogwarts a 3440x1440, menu impaginati per 768 righe](docs/screenshot.png)

**Harry Potter e il Prigioniero di Azkaban** (KnowWonder / Electronic Arts, 2004), il gioco per PC su Unreal Engine 2,
ora gira su Windows 10 e 11 da una cartella, alla risoluzione del monitor e sugli schermi larghi, in italiano e in
inglese.

Il gioco disegna con Direct3D 8, e il Direct3D 8 di Windows lo blocca all'avvio con i driver di oggi. Questo
progetto gli dà una nuova `d3d8.dll`: Direct3D 8 scritto sopra Direct3D 9, che il motore carica dalla sua cartella
`System`. I file del gioco restano invariati.

## Giocare

1. Scarica `HarryPotter-PrisonerOfAzkaban-Revived.zip` dalla pagina [Releases](../../releases) ed estrailo.
2. Avvia `Harry Potter e il Prigioniero di Azkaban\HarryPotterAzkaban.exe`, scegli la lingua (italiano o inglese) e
   schermo intero o finestra, e premi Gioca.

Nessuna installazione, nessun CD, nessun diritto di amministratore, e nel registro e in Documenti non viene scritto
niente. Salvataggi, impostazioni e log restano nella cartella del gioco.

## Cosa sistema

- **Riparte.** Il Direct3D 8 di Windows va in crash dentro il driver video due secondi dopo l'avvio (l'originale si
  blocca senza aprire la finestra). La nuova `d3d8.dll` implementa quello che usa il driver Direct3D del motore e
  lo disegna con Direct3D 9.
- **Nessuna installazione.** Il gioco è la cartella creata dal suo installatore, con i testi e le voci italiani e
  inglesi uno accanto all'altro. La cartella utente del motore
  (impostazioni, salvataggi, log) sarebbe `Documenti\Harry Potter e il Prigioniero di Azkaban`: è la cartella
  `System` del gioco. Le chiavi di registro che il gioco scrive finiscono in `registry.ini` lì accanto. DirectInput
  di Windows registra nel registro ogni programma che lo usa, quindi il mouse arriva da Raw Input.
- **Risoluzione.** Schermo intero alla risoluzione del monitor, con antialiasing 4x e filtro anisotropico 16x. I
  caratteri del motore sono immagini di dimensione fissa e i menu sono impaginati in pixel, quindi a 1440 righe i
  testi sarebbero minuscoli: il gioco riceve la forma del monitor a 768 righe (`ui_height`), e il port disegna
  comunque il 3D con tutti i pixel dello schermo.
- **Schermi larghi.** La visuale 3D mostra di più ai lati invece di tagliare sopra e sotto (Hor+).
- **Filmato del logo.** Il logo Warner Bros. c'era in un file per ogni larghezza offerta dal gioco (da 512 a 1280):
  a qualsiasi altra larghezza il motore non ne trovava nessuno e lo saltava. Il port sceglie il più grande che ci
  sta.
- **Luminosità.** Gamma, luminosità e contrasto (Opzioni) cambiavano la gamma di tutto il monitor; ora cambiano
  solo l'immagine del gioco.
- **Schermo intero.** Una finestra senza bordi sopra il monitor, senza cambiare la modalità video; Alt+Tab è
  istantaneo. Può anche girare in una finestra o nello schermo intero del gioco.
- **Velocità del gioco.** Al massimo 60 fotogrammi al secondo, come si aspettano gli script del gioco.
- **Lingua.** `language=` sceglie testi e voci; `auto` segue Windows.

I menu occupano tutta la larghezza di uno schermo largo, come nell'originale (erano disegnati per il 4:3).

## Impostazioni

`HP3Revived.ini`, nella cartella del gioco (aprilo con il Blocco note):

| Sezione | Chiave | Valori (predefinito per primo) | Effetto |
| --- | --- | --- | --- |
| `[game]` | `language` | `auto`, `it`, `en` | testi e voci; auto = italiano su un Windows italiano, altrimenti inglese |
| `[display]` | `mode` | `borderless`, `window`, `exclusive` | borderless è una finestra sopra il monitor; exclusive lo schermo intero del gioco |
| `[display]` | `width`, `height` | `0`, pixel | la dimensione dell'immagine; 0 = quella del monitor (in finestra: 5/6) |
| `[display]` | `ui_height` | `768`, `0`, righe | l'altezza per cui sono impaginati menu e testi; 0 = quella dello schermo (testi piccoli) |
| `[display]` | `widescreen` | `1`, `0` | 0 = il campo visivo originale (taglia sopra e sotto sugli schermi larghi) |
| `[display]` | `antialiasing` | `4`, `0`, `2`, `8` | campioni di antialiasing |
| `[display]` | `anisotropy` | `16`, `1`..`16` | filtro anisotropico (1 = spento) |
| `[display]` | `vsync` | `1`, `0` | aspetta l'aggiornamento del monitor |
| `[display]` | `max_fps` | `60`, `0`, un numero | fotogrammi al secondo al massimo (0 = nessun limite) |
| `[display]` | `renderer` | `d3d9`, `system` | system = il Direct3D 8 di Windows, senza le correzioni del port |
| `[launcher]` | `ask` | `1`, `0` | 0 = `HarryPotterAzkaban.exe` avvia il gioco senza chiedere (tieni premuto Maiusc per scegliere di nuovo) |
| `[port]` | `log` | `1`, `0`, `2` | `HP3Revived.log`: 0 niente, 1 avvio e problemi, 2 tutto |

Le impostazioni del motore sono in `System\hppoa.ini` e `System\User.ini` (creati al primo avvio; le Opzioni del
gioco le scrivono).

## Compilare

Servono Python 3 (con `pefile` e `capstone` solo per `tools\disasm.py`, `Pillow` per `tools\sheet.py`), 7-Zip e
Visual Studio 2022 con C++. Il gioco non è in questo repository: `tools\build.py` legge una copia installata
dell'edizione italiana (`System\hppoa.exe` MD5 `150f0d721e2ca78eab59f40aee2e857e`) e, per le voci inglesi e il logo
di EA Games, i file di gioco dell'edizione americana (il `compressed.zip` del suo CD, estratto). Le due edizioni sono
lo stesso gioco tranne la lingua.

```
powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 -Src "percorso\del\gioco\installato" -SrcEn "percorso\dei\file\americani"
```

Esegue `build.bat` (la DLL e il launcher) e `tools\build.py` (la cartella del gioco, solo dai file installati), poi scrive
`dist\Harry Potter e il Prigioniero di Azkaban\` e `dist\HarryPotter-PrisonerOfAzkaban-Revived.zip`. Si ferma se manca un file
che serve al gioco, o se la cartella contiene un salvataggio, un log o le impostazioni di una partita. Per lo
sviluppo, `python tools\build.py --src "percorso\del\gioco" --src-en "percorso\dei\file\americani" --port` crea `game\` e
`build.bat` ci mette la DLL e il launcher.

| Percorso | Contenuto |
| --- | --- |
| `wrapper\src\` | i sorgenti di `d3d8.dll` (C): `d3d8to9.c` Direct3D 8 su Direct3D 9 (scala, letture, luminosità), `display.c` finestra e dimensioni, `engine.c` la patch del motore per gli schermi larghi, `config.c` le impostazioni del motore, `dinput8.c` il mouse, `registry.c` il registro tenuto in un file, `main.c` gli hook, `test.c` / `frames.c` / `watchdog.c` i test in background |
| `wrapper\shaders\` | il pixel shader della luminosità (compilato in `wrapper\src\gamma_ps.h` con `fxc`) |
| `wrapper\HP3Revived.ini` | le impostazioni predefinite |
| `launcher\` | `HarryPotterAzkaban.exe`: chiede la lingua e la modalità video (scritte in `HP3Revived.ini`), poi avvia `System\hppoa.exe` |
| `tools\` | `build.py`, `make_dist.ps1`, `run_test.ps1` (test automatici), `sheet.py` (provino dei fotogrammi), `disasm.py`, `upkg.py` (pacchetti Unreal), script di esportazione Ghidra `ghidra\` |
| `NOTES.md` | come funzionano il gioco e il port, e le scoperte dietro ogni correzione (in inglese) |

## Test

`tools\run_test.ps1` avvia il gioco, invia input ai secondi indicati, salva i fotogrammi mostrati, lo chiude e
stampa cosa è successo, compreso un controllo di registro e Documenti. Un test resta in background, così il
computer resta utilizzabile: la finestra del gioco non viene mai attivata e resta dietro le altre, il gioco è muto
e l'input gli arriva come messaggi di finestra e dal mouse del port. Il motore usa impostazioni di test proprie
(`System\HP3Test.ini`) e i salvataggi vengono messi da parte durante il test, così quelli del giocatore non vengono
mai toccati. Una nuova partita fino all'Espresso per Hogwarts, a schermo intero:

```
pwsh -File tools/run_test.ps1 -Fullscreen -Seconds 190 -Frames 5 -Events "18:move:400,400 20:at:437,429 30:at:437,429 165:down:w 168:up:w"
```

Le variabili d'ambiente lette da `d3d8.dll` sono descritte nel [README inglese](README.md#testing).

## Licenza

Il codice di questo repository è sotto [licenza MIT](LICENSE). Harry Potter e il Prigioniero di Azkaban e i suoi
dati appartengono ai rispettivi titolari dei diritti.

## Supporto

Questo progetto è gratuito. Se ti è utile, puoi [offrirmi un caffè su Ko-fi](https://ko-fi.com/xsauroxplayer).
