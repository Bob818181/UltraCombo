# Fondale 3D (Blender) per lo stage b4a9396f

Questi script ricostruiscono in 3D lo stage con le colonne d'oro e il leone, lo
rendono con Blender (Cycles) nelle 100 posizioni di camera del gioco e
producono i 100 fondali HD (1280x960) per il sistema `hd-backgrounds`
dell'emulatore.

**Qui c'è solo codice.** I dati estratti dal gioco (fotogrammi, texture,
geometria misurata, render) non sono in git e non vanno messi su GitHub. Lo
zip privato `fondale-3d-dati-privati.zip` li contiene già, così si può
ripartire da qualsiasi passaggio.

## Requisiti

- Python 3.13 con:
  - `bpy==5.3.1` (Blender come modulo Python)
  - `pycolmap==4.2.1`
  - `torch==2.15.0`
  - `spandrel==0.4.2`
  - `opencv-contrib-python-headless`
  - `numpy`, `pillow`, `scipy`, `matplotlib`
- Il modello di ingrandimento `4xNomos2_realplksr_dysample.pth`, in `models/`.
- Il disco del gioco in formato raw (`disk/kinst.raw`). Si ottiene da
  `kinst.chd` con:

  ```
  ultracombo --game ki1 --write-raw kinst.raw
  ```

  oppure con `chdman extractraw`.
- `ffmpeg`, per i video.

## Cartella di lavoro

Tutti gli script si lanciano dalla **cartella di lavoro** (`W`) e usano
percorsi relativi:

- `dec/`, `keynomos/`, `hdnomos/`
- `sfm/` (qui vanno gli script di `tools/hd3d/sfm`)

Gli script shell leggono `HD3D_WORK` (per default la cartella corrente) e `UC`
(la cartella dell'emulatore, per default `../ultracombo`).

## Passaggi

1. **Fotogrammi originali.** Esegui:

   ```
   python decode.py disk/kinst.raw dec
   ```

   Produce `dec/f000..f099.png`, i 100 fondali 320x240 decodificati dal disco.
2. **Mappa dei blocchi.** `python blockmap.py` → `blockmap.json`. Dice da
   quale fotogramma chiave viene ogni blocco.
3. **Ingrandimento.**
   1. Per ogni chiave k in {000, 014, 028, 042, 056, 071, 085, 099}:

      ```
      python up.py models/4xNomos2_realplksr_dysample.pth dec/fk.png keynomos/rawk.png
      ```

   2. Correzione leggera: `python grade.py`.
   3. Tutti i 100 fotogrammi:

      ```
      python obmc.py keynomos hdnomos
      ```

      Risultato in `hdnomos/`.
4. **Struttura dal movimento.**
   1. Copia `dec` in `sfm/img` ridotto a 640x480.
   2. `python sfm/run.py` → `sfm/sparse`.
   3. `python sfm/view.py` → `basis.npy`.
5. **Sistema di riferimento e camere.**
   1. `sfm/fit.py` → `frame.json` (pavimento a z=0).
   2. `sfm/cams.py` → `cams.json`.
   3. `sfm/cols.py` → `cols.json`.
6. **Pavimento.**
   1. `sfm/floormos.py` → `floor.png`, il mosaico del pavimento dalle 100 viste.
   2. `sfm/ffill.py`.
   3. `sfm/fpoly.py` → `floorpoly.json`.
7. **Leone.**
   1. `sfm/lionpts.py` → `lionpts.npy` e `lionpoly0.json`.
   2. `sfm/lionmesh.py` → `lionmesh.json`.
   3. `lionalpha.png` e `liontex.png` (copia di `hdnomos/f000.png`) sono nello
      zip privato.
8. **Scena Blender.** `python sfm/build.py` → `sfm/stage.blend`. Usa
   `extra.json` (colonne, lanterne, proxy, luci) e `rad.json`, configurazioni
   fatte a mano che sono nello zip privato.
9. **Render.**
   1. Scena:

      ```
      python sfm/rend.py all 128 100 sfm/full
      ```

   2. Leone:

      ```
      python sfm/rendlion.py all 128 100 sfm/lionall sfm/liontex.png
      ```

   3. Composizione: `python sfm/comp.py` → `sfm/final/`.
10. **Installazione.** Copia `sfm/final/f*.png` in
    `hd-backgrounds/b4a9396f/` accanto all'emulatore e avvialo con
    `--set video.hd_backgrounds=yes`.

Script di sola diagnostica:

- `sfm/lant.py`, `sfm/top2.py`, `metric.py`;
- `sfm/video.sh` (video di confronto; richiede anche la sequenza originale
  `seq_cmp_o`).

## Video delle mosse finali di Orchid (`finali/`)

- `runhd.sh OUTDIR FRAMES SCRIPT` lancia una partita con il fondale 3D partendo
  da `start.state`, uno stato salvato al fotogramma 4400 (nello zip privato).
- `mkvid.py` registra i 4 segmenti (Ultra, Humiliation, Heart attack,
  Rana) e li unisce in `orchid-mosse-finali-3d.mp4`.

## Emulatore (`src/hdbg.c`)

Rispetto al ramo `hd-backgrounds`, il fondale HD resta agganciato anche nei
momenti difficili:

- **Tinta e oscuramento.** Durante i lampi rossi e gli oscuramenti impara al
  volo una tabella colore (LUT).
- **Scossa.** Stima lo scuotimento verticale dello schermo.
- **Spostamenti.** Tollera piccoli spostamenti di mezzo pixel.
- **Posizione.** Usa una sola posizione di visualizzazione per fotogramma.

Riguarda solo il disegno: gli stati di gioco non cambiano.
