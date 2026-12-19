# ScreenshotCropAndStore (C++ / Win32 / Direct2D)

![demo](./ScreenshotCropAndStore.gif)

Portage natif du prototype C#/WinForms, pensé pour une fluidité maximale de l'overlay de
sélection : le rendu passe de logiciel (GDI+, CPU) à **accéléré GPU (Direct2D)**, synchronisé
au rafraîchissement de l'écran (vsync) via `EndDraw()`. Résultat : on peut redessiner l'écran
entier à chaque mouvement de souris sans les optimisations "dirty rect" qui étaient
nécessaires côté GDI+.

## Fonctionnalités (identiques à la version C#)

- **Impr écran** : capture tout le bureau virtuel (curseur inclus), overlay plein écran pour
  cadrer la zone (glisser-déposer, `Échap` pour annuler).
- **Ctrl + Impr écran** : reprend une capture fraîche, recadrée automatiquement sur la
  dernière zone sélectionnée — sans repasser par le cadrage à la souris.
- **Loupe** (32×32 px source, zoom ×8, rendu net nearest-neighbor) qui suit le curseur, avec
  réticule sur le pixel exact et grande croix de visée (vide au centre).
- **Lignes de repérage** horizontale/verticale plein écran suivant le curseur.
- Copie presse-papier (`CF_DIB`) + enregistrement PNG horodaté (`AAAA-MM-JJ_HH-mm-ss.png`)
  dans un dossier configurable.
- Icône dans le tray (menu : nouvelle capture, répéter la dernière zone, ouvrir/changer le
  dossier, démarrage avec Windows, quitter).
- Démarrage automatique via `HKCU\...\Run` (pas de droits admin nécessaires).

## Pourquoi c'est plus fluide qu'en C#/GDI+

GDI+ (WinForms) rasterise les formes en logiciel, sans synchronisation d'affichage : chaque
`Invalidate()` déclenche un travail CPU non coordonné avec le taux de rafraîchissement de
l'écran, d'où les saccades malgré les optimisations de zone. Direct2D, lui, s'appuie sur le
GPU et se présente via DWM en étant nativement cadencé au vsync — c'est le même mécanisme que
les compositeurs de bureau ou les jeux utilisent pour un rendu fluide.

## Build

1. Ouvrir `ScreenshotCropAndStore.sln` dans Visual Studio 2022 (charge de travail **"Développement
   Desktop en C++"**).
2. Sélectionner la configuration `Release` / `x64`.
3. Compiler (`Ctrl+Maj+B`). L'exécutable est généré dans `bin\Release\ScreenshotCropAndStore.exe`.

Aucune dépendance externe : tout repose sur des bibliothèques Windows natives (Direct2D,
DirectWrite, WIC, GDI, Shell32) déjà présentes sur Windows 10/11. Pas de runtime à installer,
pas de package NuGet/vcpkg — l'exécutable est autonome et très léger (quelques centaines de
Ko).

## ⚠️ À propos de la fiabilité de ce code

Ce portage a été écrit sans pouvoir être compilé ni testé dans l'environnement où il a été
généré (pas de toolchain Windows/MSVC disponible). Le code C++/COM (Direct2D, DirectWrite,
WIC) est plus pointu que le C#/WinForms de la première version, où j'étais plus confiant sur
la syntaxe exacte des API. Si la compilation échoue, **envoie le message d'erreur exact du
compilateur** (fichier, ligne, code d'erreur) — je corrigerai immédiatement. Les points les
plus susceptibles de nécessiter un ajustement mineur :
- Signatures exactes de certains appels Direct2D/DirectWrite selon la version du SDK Windows
  installée.
- `WindowsTargetPlatformVersion` dans le `.vcxproj` (`10.0`, résolu automatiquement par Visual
  Studio vers le SDK installé le plus récent — à vérifier si erreur de SDK introuvable).

## Premier lancement

- Dossier par défaut des captures : `Images\Captures` dans le profil utilisateur.
- "Démarrer avec Windows" activé par défaut au premier lancement.
- Même point d'attention Windows 11 que la version C# : si *Paramètres > Accessibilité >
  Clavier > "Utiliser la touche Impr écran pour ouvrir la capture d'écran"* est activé,
  désactive-le pour éviter un déclenchement en double avec l'outil Windows.

## Pistes d'amélioration possibles

- Utiliser l'API de duplication de bureau (DXGI Desktop Duplication) au lieu de `BitBlt` pour
  la capture initiale — gain surtout utile en cas de captures très fréquentes ou d'options
  HDR/multi-GPU avancées ; `BitBlt` reste largement suffisant ici car la capture n'a lieu
  qu'une fois par screenshot, pas à chaque frame.
- Éditeur d'annotations post-capture (flèches, texte, floutage), en réutilisant `Overlay.cpp`
  comme base.

## Post-its (image épinglée à l'écran)

Menu de l'icône de la barre des tâches → **Ouvrir une image comme un post-it**. Le sélecteur s'ouvre sur la dernière capture enregistrée, présélectionnée, et permet aussi de choisir une autre image prise en charge par Windows.

- Fenêtre sans bord, au premier plan par défaut, à l'échelle 1:1 de l'image.
- **Glisser** : déplacer. **Bords/coins** : redimensionner (ratio conservé).
- **Molette** : zoom autour du curseur. **Alt + molette** : opacité.
- **Clic droit** : toujours au premier plan (bascule), échelle 1:1, opacité (panneau avec slider de
  200 px, se ferme au clic ailleurs), mode traversable, fermer, et (après une ligne de séparation) **Fermer et supprimer…**
  (confirmation par boîte de message ; le fichier PNG de la capture part dans la corbeille).
- **Mode traversable** (global) : les clics passent à travers tous les post-its. Pour le désactiver :
  menu de l'icône ou **Ctrl+Maj+Impr écran**.
- Menu de l'icône : **Fermer tous les post-its**.
- Le contour fin (1 px) est **ajouté autour** de l'image, il n'en masque aucun pixel. Réglages dans
  `PostIt.cpp` : `kDrawThinBorder` (désactiver), `kBorderColor` (couleur), `kSliderWidthPx` (largeur du slider).

## Notification de capture

Cliquer sur la notification « Capture enregistrée » ouvre un petit menu :
- **Ouvrir une image comme un post-it** ;
- **Afficher dans l'explorateur** (le fichier est sélectionné).

Les autres notifications (erreurs, mode traversable) ne déclenchent rien au clic.
