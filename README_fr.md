LinAlg SM 6.10 : deux erreurs de biais silencieuses sur AMD RDNA4
=================================================================

(English version: [README.md](README.md))

Cas minimaux pour deux défauts du pilote avec l'API HLSL LinAlg Matrix officielle (`dx/linalg.h`, `MatrixScope::Thread`),
tout en F16. Les deux donnent des valeurs plausibles mais fausses : pas de NaN, pas de message d'erreur, pas de retrait du
périphérique.

- **Anomalie A : un biais constant est ignoré.** `MultiplyAdd`, avec un biais connu à la compilation, se comporte comme
  si le biais valait 0 quand la matrice a 32 ou 64 lignes. Avec 16 lignes, le résultat est juste, sauf avec `[WaveSize(64)]`.
- **Anomalie B : un biais ajouté après `Multiply` est mélangé** quand le résultat entre dans un second produit
  matrice × vecteur. L'erreur se répète tous les 32 threads (tous les 64 avec `[WaveSize(64)]`).

## Contournements

**Une seule règle évite les deux : donner le biais à `MultiplyAdd`, et le lire dans un tampon ou un constant buffer.**
Vérifié sur RX 9060 XT, pilote 26.20.12.04.

| Bug | Contournement | Coût / remarques |
|---|---|---|
| **A.** Biais constant ignoré | Lire le biais dans un tampon ou un constant buffer, jamais dans une constante de compilation. S'il doit rester dans le shader : `b[i] = BIAS[i] + (half)zero`, où `zero` est un 0 lu dans un constant buffer. | Tampon ou constant buffer : aucun coût mesurable. Constante + 0 : même temps avec 32 et 64 neurones par couche, mais 0,32 ms au lieu de 0,22 avec 16 (une seule mesure). |
| **B.** Biais ajouté après `Multiply` mélangé | Remplacer `Multiply(W, x) + b` par `MultiplyAdd(W, x, b)`, avec `b` lu comme pour A (un `b` constant déclencherait A). | Aucun coût mesurable. |
| **A et B avec `[WaveSize(64)]`** | Même règle, et le **vecteur d'entrée** ne doit pas non plus être une constante de compilation. Le plus simple : ne pas forcer `[WaveSize(64)]`. | Avec 64, vérifié sur une seule couche : voir [WaveSize](#wavesize). |

Avec la taille de vague par défaut, ces corrections ont été vérifiées sur un petit réseau de 16, 32 et 64 neurones par couche :
0 pixel sur 2 073 600 hors d'une tolérance de 2 %.

Ces essais ne corrigent **pas** l'anomalie B (sortie identique bit à bit à la sortie fausse) :
- `MultiplyAdd` avec un biais nul, puis + biais ;
- un biais lu à un indice qui dépend du thread ;
- l'addition faite en FP32.

La même API a deux autres bugs, un plantage et des valeurs fausses avec des blocs de threads incomplets :
[leurs contournements](https://github.com/Anthropia-tool/amd-rdna4-linalg-thread-issue#workarounds) (en anglais).

## Configuration testée

Testé sur : Radeon RX 9060 XT (RDNA4, 0x7590), AMD Software 26.20.12.04 (pilote 32.0.32012.4004),
Agility SDK 1.621.0, DXC 1.10.2611, Windows 11 (build 26300).

Portée : constaté avec le pilote Windows d'AMD. Linux n'est pas testé : les programmes D3D12 y passent par vkd3d-proton et,
le plus souvent, par le pilote Mesa RADV, dont le compilateur de shaders est différent ; le résultat peut donc changer.

L'anomalie B est peut-être la même qu'un problème signalé à AMD de façon indépendante : le résultat d'un `Multiply` de portée
Thread revient avec ses moitiés de 8 éléments échangées entre des lanes distantes de 16, quand il alimente aussi un second
`Multiply` ([commentaire du ticket intel/tsnc n° 10](https://github.com/intel/tsnc/issues/10#issuecomment-8047552344)).

## Lancer les cas

- Sans compiler : `prebuilt\run_all.bat`.
- Depuis les sources : `build.bat` dans une invite « x64 Native Tools Command Prompt for VS » (il faut DXC 1.10.2611), puis
  `run_all.bat`.

Le mode développeur n'est pas nécessaire. Chaque cas lance un groupe de 64 threads, tous actifs, qui font tous le même
calcul. Les données sont de petits entiers, exacts en F16 : le résultat exact est connu, et tout écart est une erreur.

| cas | ce qu'il fait | valeurs fausses |
|---|---|---|
| `A_ConstantBias32` | `MultiplyAdd`, 32 lignes, biais constant | **2048 sur 2048**, toutes égales au résultat avec biais = 0 |
| `A_ConstantBias16` | pareil avec 16 lignes | 0 sur 1024 |
| `A_BufferBias32` | 32 lignes, biais lu dans un tampon | 0 sur 2048 |
| `A_ConstantPlusZero32` | 32 lignes, biais constant + un 0 lu dans un constant buffer | 0 sur 2048 |
| `B_MultiplyThenAdd` | `y = Multiply(W, z) + b`, puis `MultiplyAdd(W, y, 1)` | **992 sur 1024** ; les 1024 sont égales à la prédiction « biais mélangé » |
| `B_MultiplyAdd` | même chaîne, `y = MultiplyAdd(W, z, b)` | 0 sur 1024 |
| `B_PlainLoops` | comme `B_MultiplyThenAdd`, second produit en simples boucles F16 | 0 sur 1024 |

Sortie complète : [output_rx9060xt.txt](output_rx9060xt.txt). Dans `B_MultiplyThenAdd`, les threads 0 et 16 affichent des
valeurs différentes alors qu'ils font le même calcul.

## Le biais mélangé (anomalie B)

Les produits sont justes ; seul le biais est faux. Dans chaque groupe de 16 composantes :

| threads de chaque bloc de 32 | les composantes 0-7 reçoivent | les composantes 8-15 reçoivent |
|---|---|---|
| attendu, tous les threads | `b[0..7]` | `b[8..15]` |
| 0 à 15 | `b[0..7]` | `b[0..7]` |
| 16 à 31 | `b[8..15]` | `b[8..15]` |

La moitié du biais semble choisie d'après le numéro du thread au lieu du numéro de la composante.
Avec une évaluation par pixel, cela donne un motif qui se répète tous les 32 pixels.

## WaveSize

Tout le reste de ce fichier a été mesuré sans attribut `WaveSize` : le pilote choisit alors 32 (vérifié avec
`WaveGetLaneCount()`). Même carte, même pilote, mêmes groupes de 64 threads actifs, valeurs fausses pour chaque cas (variantes
des shaders non fournies ici) :

| cas | sans attribut ou `[WaveSize(32)]` | `[WaveSize(64)]`, entrée constante | `[WaveSize(64)]`, entrée non constante |
|---|---|---|---|
| `A_ConstantBias32` | 2048 sur 2048 | 1984 sur 2048 | 2048 sur 2048 |
| `A_ConstantBias16` | 0 sur 1024 | **960 sur 1024** | **1024 sur 1024** |
| `A_BufferBias32` | 0 sur 2048 | **1856 sur 2048** | 0 sur 2048 |
| `A_ConstantPlusZero32` | 0 sur 2048 | **1856 sur 2048** | 0 sur 2048 |
| `B_MultiplyThenAdd` | 992 sur 1024 | 1024 sur 1024 | 1024 sur 1024 |
| `B_MultiplyAdd` | 0 sur 1024 | **1024 sur 1024** | **1024 sur 1024** |
| `B_PlainLoops` | 0 sur 1024 | **1024 sur 1024** | 0 sur 1024 |

« Entrée constante » : le shader de ce dépôt, où le vecteur d'entrée est lui-même une constante de compilation. « Entrée non
constante » : on lui ajoute un 0 lu dans un constant buffer. Avec 32, les deux donnent les mêmes résultats.

- `[WaveSize(32)]` ne change rien.
- **L'anomalie A est plus large avec 64 :** le biais constant est ignoré aussi avec 16 lignes, et un vecteur d'entrée constant est lu
  comme 0. C'est pourquoi les cas témoins échouent aussi. `B_MultiplyAdd` reste faux avec une entrée non constante, car le biais de
  sa seconde couche est une constante.
- **L'anomalie B prend un autre motif avec 64 :** il se répète tous les 64 threads, par tranches de 4 composantes au lieu de 8. Chaque
  tranche est répétée quatre fois pour remplir les 16 composantes :

| threads | taille de vague 32 : biais reçu | taille de vague 64 : biais reçu |
|---|---|---|
| 0 à 15 | `b[0..7]`, deux fois | `b[0..3]`, quatre fois |
| 16 à 31 | `b[8..15]`, deux fois | `b[4..7]`, quatre fois |
| 32 à 47 | `b[0..7]`, deux fois | `b[8..11]`, quatre fois |
| 48 à 63 | `b[8..15]`, deux fois | `b[12..15]`, quatre fois |

Dans les deux cas, chaque bloc de 16 threads reçoit une tranche de 256 / (taille de vague) composantes.

Avec 64, le contournement n'a été vérifié que sur une couche : biais **et entrée** inconnus du compilateur, biais donné à `MultiplyAdd`.
Une chaîne sans aucune constante n'a pas été testée.

## Effet sur un petit réseau

Réseau 16 -> L -> L -> 16 (ReLU), poids tirés au hasard, 1920x1080 évaluations. Les 16 sorties de chaque pixel sont
comparées à un calcul FP32 du processeur, qui part des mêmes nombres F16. Erreur moyenne, rapportée à la valeur absolue
moyenne d'une sortie (mesurée avec un autre banc, non fourni ici) :

| façon de donner le biais | L = 16 | L = 32 | L = 64 | période |
|---|---|---|---|---|
| `MultiplyAdd`, biais lu dans un tampon ou un constant buffer | 0,07 % | 0,05 % | 0,07 % | aucune |
| `MultiplyAdd`, biais constant | 0,07 % | **21,4 %** | **22,3 %** | aucune |
| `Multiply`, puis + biais (constant ou lu dans un tampon) | **30,8 %** | **22,4 %** | **22,9 %** | **32 pixels** |
| `MultiplyAdd`, biais constant + un 0 lu dans un constant buffer | 0,07 % | 0,05 % | 0,07 % | aucune |

La première ligne correspond à l'arrondi normal du F16. Dans tous les cas, dix calculs de suite donnent le même résultat
bit à bit.

## Ce qui est sûr

Anomalie A
- Avec une seule couche, le biais réellement ajouté vaut 0 pour tous les threads et toutes les lignes. Constaté avec des
  matrices 32x16, 32x32, 64x16 et 64x64 (lignes x colonnes) ; pas constaté en 16x16, 16x32 et 16x64
  (avec la taille de vague par défaut).
- Dans le réseau, mettre à 0 les biais des couches cachées dans le calcul du processeur redonne la sortie de la carte, à la
  précision du F16.
- Le DXIL est correct : les constantes du biais sont dans l'appel `linAlgMatVecMulAdd`. La perte se fait dans le pilote.

Anomalie B
- La règle ci-dessus donne exactement les entiers faux de `B_MultiplyThenAdd`, pour les 64 threads. Elle redonne aussi les
  sorties fausses du réseau à L = 16, 32 et 64, à la précision du F16.
- Il faut deux produits matrice × vecteur. Une couche seule est juste, un biais ajouté après la dernière couche est juste,
  et des `Multiply` enchaînés sans biais sont justes.
- Une chaîne où un seul des deux produits passe par LinAlg est juste.
- Le DXIL est correct (`linAlgMatVecMul`, `fadd`, `linAlgMatVecMul`). `-Od`, `-HV 2021` ou `202x`, `precise` et des
  additions composante par composante donnent tous la même erreur.

## Ce qui n'est pas sûr

- L'endroit exact dans le pilote. La règle de l'anomalie B est déduite des sorties, pas lue dans le code du pilote.
- Le nombre de lignes où commence l'anomalie A, entre 16 et 32. Seuls 16, 32 et 64 ont été testés.
- Si la portée Wave, les matrices FP8, Vulkan ou les pilotes Linux sont touchés.

## Limites

Une seule carte, une seule version du pilote, un seul tirage de poids pour le réseau. Les chiffres du réseau portent sur tous
les pixels ; les cas à une couche et en chaîne de ce banc ont été vérifiés sur ses 262 144 premiers pixels, et la règle de
l'anomalie B sur les 65 536 premiers.

## Fichiers

- `shaders_bias.hlsl` : les sept cas (deux faux, cinq témoins)
- `repro.cpp` : programme D3D12 autonome, sans framework ; calcule le résultat exact et compare
- `build.bat`, `run_all.bat` : tout compiler ; lancer chaque cas dans son propre processus
- `output_rx9060xt.txt` : sortie de `run_all.bat` sur le système ci-dessus
- `prebuilt/` : `repro.exe`, les fichiers `.cso`, leur désassemblage DXIL et `D3D12Core.dll` (Agility SDK 1.621.0)
