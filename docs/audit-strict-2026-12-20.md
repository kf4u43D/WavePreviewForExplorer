# Deuxième audit d’AudioPreview pour Explorer

Le 20 décembre 2026, j’ai comparé le projet à la [première passe](audit-2026-12-20.md)
du même jour. Les deux archives restent distinctes. Les chiffres ci-dessous
sont des mesures locales x64 avec MSVC 19.44 et le SDK Windows 10.0.26100.0.

## Ce qui change pour l’utilisateur

- Le volet affiche le format et les canaux sous le nom, puis une échelle de temps
  quand la hauteur le permet. Les données techniques passent en liste dans les
  volets étroits. Le bouton Windows conserve son libellé et le focus clavier.
- Espace lance ou arrête la lecture si le raccourci est actif. Échap annule
  la préparation audio ou arrête la lecture.
- La fenêtre d’installation est redimensionnable, suit le DPI de l’écran
  et utilise les sélecteurs natifs pour les fichiers et les dossiers.
- Les WAV PCM 8, 16, 24 et 32 bits et les WAV IEEE flottants 32 et 64 bits
  sont pris en charge, y compris les variantes extensibles validées. La sortie
  audio reste en PCM16. Les formats compressés, AIFF et RF64 restent hors périmètre.

| Volet clair | Volet étroit |
| --- | --- |
| ![Aperçu de 420 pixels](assets/preview-light.png) | ![Volet de 164 pixels](assets/preview-narrow.png) |

![Volet sombre avec position de lecture simulée](assets/preview-playing.png)

Les images proviennent de fenêtres Win32 masquées avec un son synthétique de
quatre secondes. La position de lecture a été simulée sans envoyer de son au
périphérique. [Voir aussi le volet sombre](assets/preview-dark.png) et
[l’installateur avec des chemins de démonstration](assets/installer.png).

## Stabilité et coûts résiduels

| Cas | Comportement vérifié ou limite |
| --- | --- |
| Changement rapide de sélection | Le volet abandonne le travail précédent et ignore les résultats tardifs. Le délai d’attente d’un chargement est de 30 s. |
| Pilote audio lent | Ouverture, préparation, lecture, position et fermeture passent par le pool Windows. Le volet signale une erreur après 8 s sans progression. Les tests simulent les blocages et les échecs. |
| Arrêt pendant la lecture | Le pilote conserve l’accès au tampon tant qu’il signale que l’en-tête est encore utilisé. Deux sessions simultanées maximum par processus limitent les ressources retenues. |
| Vignette lente | Le décodeur contrôle un délai d’une seconde entre les lectures. La vignette peut manquer après expiration. Une lecture système ou un accès au cache peut dépasser ce délai. |
| Affichage pendant la lecture | Une surface GDI conserve le tracé et les métadonnées. Seuls le compteur et les emplacements du curseur sont invalidés. La surface est limitée à 2 097 152 pixels, soit 8 Mio en 32 bits. Elle est libérée à l’arrêt. |
| Très gros fichiers | Les flux, l’entrée de lecture et le tampon PCM ont chacun une limite de 256 Mio. Plusieurs tampons peuvent coexister, notamment sur un flux sans accès aléatoire. Le calcul d’onde depuis un chemin utilise des blocs. |

L’annulation est coopérative. Un pilote ou un fournisseur de flux qui ne rend
jamais la main peut retenir des ressources jusqu’à la fin du processus. Les
délais du volet mettent fin à l’attente côté interface. Le cache reste indexé
par chemin, taille, date, résolution et version. Une réécriture préservant
ces identifiants peut laisser une ancienne forme d’onde.

## Mesures

| Opération | Première passe | Deuxième passe |
| --- | ---: | ---: |
| Forme d’onde PCM16 stéréo, 768 points | 35,14 à 58,57 ms | 5,00 à 8,17 ms |
| Conversion PCM24 stéréo en PCM16 | 87,25 à 119,69 ms | 16,02 à 25,05 ms |
| Vignette de 256 px, flux PCM16 stéréo de 256 Mio | 562 à 579 ms | 103 à 125 ms |
| 100 rendus du volet de 420 × 460 px | 177,63 ms | 36,39 ms |
| 100 rendus du volet de 315 × 400 px | 148,01 ms | 31,41 ms |

Les deux premières lignes mesurent 4 194 304 trames en mémoire, avec MSVC
`/O2`. Les valeurs sont les médianes de deux séries de neuf appels après
échauffement, dans les deux ordres. Pour les vignettes, deux séries de trois
appels après échauffement ont utilisé un IStream en mémoire à 48 kHz. Le rendu
écrit directement dans la DIB BGRA. Le test du volet avance de 40 ms par image
et utilise `WM_PRINTCLIENT` et `GdiFlush` sur cinq séries mesurées après
échauffement. Ces essais excluent le disque, les performances d’Explorer et le
pilote audio réel. La charge de la machine fait varier les temps.

## Dépendances et taille

La bibliothèque de test GoogleTest et le manifeste vcpkg ont été retirés.
CTest découvre les scénarios du lanceur C++20 interne. Les outils de construction
incluent CMake et, sur cette machine, Ninja. Les dix exécutables et DLL Release
inspectés avec les outils MSVC importent directement des composants Windows et
du runtime Microsoft Visual C++ uniquement. Six contrôles automatisés vérifient
les imports des trois binaires livrés et des trois exécutables de test. Ils
vérifient les noms importés, sans établir la provenance de chaque module chargé
dynamiquement. Les indicateurs ASLR, NX et Control Flow Guard ont été vérifiés
sur les trois binaires distribués.

Les sources communes de l’extension sont compilées une fois par configuration.
L’édition de liens Release optimise l’ensemble du programme. Le décodeur conserve
l’optimisation de vitesse et les autres composants privilégient la taille.

| Fichier | Première passe, octets | Deuxième passe, octets |
| --- | ---: | ---: |
| AudioPreviewShellExtension.dll | 191 488 | 184 832 |
| AudioPreviewInstaller.exe | 252 928 | 205 312 |
| AudioPreviewInstallerGui.exe | 234 496 | 193 024 |
| Ensemble des trois binaires | 678 912 | 583 168 |
| Archive avec les notices | 305 794 | 271 308 |

## Vérifications

- **137 contrôles réussis dans chaque configuration**, Debug et Release.
  Les 112 anciens noms de tests sont conservés. Les 25 ajouts comprennent
  19 scénarios fonctionnels et six contrôles d’imports. Les 23 tests de registre
  de chaque configuration utilisent des clés HKCU temporaires isolées.
- 101 cas du moteur, du cache, du volet, de la lecture simulée et des vignettes
  sont passés sous AddressSanitizer sans diagnostic. Cinq scénarios de concurrence
  et de déchargement ont chacun réussi 30 exécutions supplémentaires.
- Le lanceur a été contrôlé avec des erreurs volontaires, des exceptions, une
  omission explicite et un cas inconnu. Le contrôle des imports a également
  détecté un import hors liste sur un outil de développement.
- Compilation directe avec MSVC et vérification de fichiers PCM16, PCM32,
  float32 et float64, du rendu bitmap, des vignettes et du rejet d’une image
  fournie comme audio. Une compilation Release distincte sans tests a réussi.
- Archive extraite et six fichiers comparés par SHA-256. L’empreinte de
  `AudioPreviewForExplorer-20261220-strict-x64.zip` est
  `f7dd32ed9d72dfd0a1a3ec94bc29d7b1e41b9a123e5eff7b3895cd829393c879`.

Le générateur Visual Studio n’a détecté aucune instance enregistrée sur cette
machine. La compilation CMake a utilisé Ninja Multi-Config avec les mêmes outils
MSVC. Le workflow de publication GitHub utilise désormais la CLI GitHub pour les
tags. Il n’a pas été exécuté à distance.

Aucune installation ni relance d’Explorer n’a été effectuée. Il reste à vérifier
dans une session Windows dédiée les changements de périphérique audio,
l’intégration réelle dans Explorer, la mise à jour et la désinstallation,
le passage entre écrans et les partages réseau. Cet audit du projet ne permet
pas de déterminer si le système a été compromis. Voir le [plan d’essais](testing-plan.md).
