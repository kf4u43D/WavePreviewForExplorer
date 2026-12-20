# Compilation Windows x64

Le projet, les outils de diagnostic et les tests se compilent avec MSVC C++20,
le SDK Windows et CMake 3.26 ou plus récent. La compilation ne télécharge aucun
paquet. Le chargement des binaires Release requiert les bibliothèques Microsoft
Visual C++ x64. CTest est livré avec CMake.

Depuis la racine du dépôt, avec une installation Visual Studio 2022 ou Build Tools
enregistrée dans Windows, lancer dans PowerShell

```powershell
powershell -ExecutionPolicy Bypass -File scripts\full-build.ps1 -BuildDir build-native -Configuration Release
```

Si le compilateur et le SDK sont déjà configurés dans une console développeur x64
avec Ninja, la variante suivante évite la détection de l’instance Visual Studio.

```powershell
chcp.com 65001
powershell -ExecutionPolicy Bypass -File scripts\full-build.ps1 -BuildDir build-ninja -Generator "Ninja Multi-Config" -Configuration Release
```

Un dossier de compilation neuf évite de réutiliser un ancien fichier de chaîne
d’outils ou des objets produits avec d’autres en-têtes. Utiliser le même encodage
de console pour les compilations incrémentales avec Ninja. Le paramètre
`-NoTests` permet d’omettre les cibles de test.

Les tests du registre créent puis suppriment des clés temporaires sous HKCU.
Le contrôle des imports utilise `link.exe /dump /dependents`. Le détail des
validations et des essais manuels figure dans le [plan de test](testing-plan.md).
