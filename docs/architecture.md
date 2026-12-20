# Architecture technique

Le projet expose deux providers COM : un volet d'aperçu et un générateur de
miniatures WAV. L'enregistrement est assuré par l'installateur natif, avec des
scripts de développement utilisant le même moteur.

## Décodage

`AudioEngine/Decoders/WavDecoder` partage la validation RIFF et le décodage entre
les fichiers, les tampons et les flux COM repositionnables. Il produit les métadonnées,
les extrema et les échantillons PCM16 à partir de PCM 8, 16, 24 ou 32 bits et de flottants IEEE 32 ou 64 bits. La lecture par blocs utilise au plus 64 Kio
par requête. Le PCM16 mono ou stéréo est transféré directement dans le tampon final.
Les bornes des chunks, les formats et les calculs de tailles sont vérifiés avant
l'allocation et l'accès aux échantillons. L'annulation utilise un stop_token.

## Aperçu COM

Initialize conserve la source sans lire ni convertir tout le fichier. DoPreview
crée une fenêtre Win32 puis lance un travail dans le pool Windows. Les IStream
sont transférés entre appartements COM par marshaling. Seules les lectures du
même objet COM sont sérialisées. Les flux sans taille connue ou sans accès
aléatoire utilisent un tampon de relecture borné, sans fichier temporaire.

Chaque travail conserve un état indépendant et une référence au module DLL.
Le volet récupère les résultats sur son thread via un timer. Unload demande
l'annulation et abandonne l'état, sans attendre le worker ; aucun worker ne
conserve de pointeur vers le volet ni de HWND. Deux travaux au plus décodent en
parallèle. Une lecture externe déjà bloquée ne peut pas toujours être interrompue.

La classe de fenêtre utilise le HINSTANCE de la DLL, empêche son déchargement
pendant son existence et est désinscrite après fermeture de sa dernière fenêtre.

## Audio et rendu

La conversion PCM16 est déclenchée à la demande ou par la lecture automatique.
`PlaybackSession` gère les opérations WinMM dans le pool Windows, y compris
l’ouverture, le suivi de position et la fermeture. Le volet signale l’annulation
par événement. Le travail conserve son tampon tant que le pilote renvoie
`WAVERR_STILLPLAYING`. Au plus deux sessions peuvent occuper les pilotes dans
un processus. L’entrée et la sortie PCM sont plafonnées à 256 Mio chacune.
Le volet abandonne une lecture de source après 30 s et signale une erreur après
8 s sans progression du périphérique.

Les vignettes écrivent directement dans une DIB BGRA. Le décodeur vérifie
un budget d’une seconde entre les lectures. L’accès au cache et les appels
système bloquants ne sont pas préemptibles. Les deux rendus agrègent les points
par colonne de pixels. Pendant la lecture, le volet conserve une surface GDI
de 2 097 152 pixels au maximum, actualise le temps et invalide les deux positions
du curseur. Il libère la surface à l’arrêt et la recrée après une modification
de taille ou du thème. Les fenêtres trop grandes utilisent le dessin direct.
Le bouton natif, les couleurs de l’hôte, le contraste élevé et le DPI de
la fenêtre font partie du rendu.

## Cache et installation

Le cache binaire optionnel est décrit dans [cache-format.md](cache-format.md).
Il sert les fichiers avec un chemin stable et ignore les données invalides.

L'installateur conserve les valeurs antérieures des associations et leurs clés
exactes. Il les restaure uniquement si elles appartiennent toujours à AudioPreview.
Les tests d'installation utilisent des racines de registre isolées.
Voir [installer.md](installer.md) et [testing-plan.md](testing-plan.md).
