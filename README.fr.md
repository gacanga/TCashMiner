# TCashMiner

Mineur GPU NVIDIA libre et sans frais pour **TCASH (TCSH)**, Equihash (200,9) avec le hachage de liste BLAKE3 de TCASH.
Minage en pool et en solo, toutes les cartes dans un seul processus. Windows, Linux et HiveOS.

[English version](README.md)

- **0 % de frais de développeur.** Rien n'est miné pour quelqu'un d'autre.
- **Minage en pool** par stratum (style Zcash), par exemple `pool.tcash.one:3334` (port GPU, 0 % de frais de pool),
  avec bascule de secours.
- **Minage en solo** sur votre propre nœud TCASH (zebrad) : `getblocktemplate` / `submitblock`, la récompense va à
  l'adresse `[mining] miner_address` du nœud.
- **Détecte les cartes et s'adapte.** Au démarrage, chaque carte est identifiée (nom, compute capability, nombre de SM,
  mémoire), l'image de noyaux qui lui correspond est chargée, un auto-contrôle BLAKE3 tourne sur la carte (le mineur
  refuse de miner sur une carte en désaccord avec le CPU), puis le nombre d'instances de solveur par carte (1 à 6) est
  mesuré une fois par modèle de carte et gardé dans `tcashminer_tune.txt`.
- **De Maxwell (GTX 9xx) aux RTX 50xx.** Noyaux précompilés pour sm_50, 52, 60, 61, 70, 75, 80, 86, 89, 90, 100, 120,
  plus du PTX pour les cartes plus récentes. Aucun CUDA Toolkit à installer : seulement le pilote NVIDIA (525 ou plus
  récent ; 570 ou plus récent pour les RTX 50xx).
- Chaque solution est vérifiée au CPU avant envoi.
- Statistiques HiveOS (Sol/s, température, ventilateur par carte, acceptées / rejetées) via un petit fichier d'état JSON.

## Performances

| Carte | Sol/s par carte | Remarques |
|---|---|---|
| P104-100 (Pascal, sm_61) | environ 370 | 5 cartes sur un CPU 4 cœurs, 4 instances par carte (auto) |
| RTX 5070 Ti (Blackwell, sm_120), d'origine | 1 130 à 1 235 | retour d'un utilisateur |

P104-100 mesurée par nous ; RTX 5070 Ti selon le retour d'un utilisateur. Les autres générations exécutent le même code
et sont vérifiées au démarrage par l'auto-contrôle sur la carte ; vos résultats sur d'autres cartes sont les bienvenus
(ouvrez une issue avec la sortie de `--bench 60`).

## Démarrage rapide

### Windows

1. Décompressez `TCashMiner-1.0.0-windows.zip`.
2. Modifiez `tcashminer.conf` : mettez votre adresse TCASH dans `user=YOUR_TCASH_ADDRESS.rig1`.
3. Lancez `start.bat` (il relance le mineur s'il s'arrête).

`test.bat` vérifie le code CPU et chaque carte avec les vecteurs officiels TCASH ; `bench.bat` mesure les Sol/s.

### Linux

```
tar xzf TCashMiner-1.0.0-linux.tar.gz
cd TCashMiner-1.0.0-linux
nano tcashminer.conf          # votre adresse TCASH dans user=
./start.sh
```

Le binaire tourne sur tout Linux x86-64 avec glibc 2.17 ou plus récent et le pilote NVIDIA (`libcuda.so.1`).

### HiveOS

Feuille de vol (flight sheet) :

| Champ | Valeur |
|---|---|
| Coin | TCSH |
| Wallet | votre adresse TCASH |
| Miner | Custom |
| Installation URL | `https://github.com/gacanga/TCashMiner/releases/download/v1.0.0/tcashminer-1.0.0.tar.gz` |
| Hash algorithm | equihash200_9 |
| Wallet and worker template | `%WAL%.%WORKER_NAME%` |
| Pool URL | `pool.tcash.one:3334` (plusieurs URL séparées par des espaces = secours) |
| Pass | `x` |
| Extra config arguments | facultatif, une ligne `clé=valeur` par réglage, par exemple `gpus=0,1` ou `instances=4` |

Pour le solo sous HiveOS, mettez votre nœud dans Pool URL : `http://IP_DU_NOEUD:8532`.

Scripts utiles dans `/hive/miners/custom/tcashminer/` : `test_gpus.sh`, `bench.sh` (arrêtez d'abord le mineur avec
`miner stop`) et `retune.sh` (refaire la mesure des instances au prochain démarrage).

## Minage en solo

1. Faites tourner un nœud TCASH (zebrad de tcash-core) entièrement synchronisé.
2. Dans son `zebrad.toml` :
   ```toml
   [mining]
   miner_address = "VOTRE_ADRESSE_TCASH"

   [rpc]
   listen_addr = "127.0.0.1:8532"
   enable_cookie_auth = false
   ```
   Avec `enable_cookie_auth = true`, donnez au mineur le contenu du fichier `.cookie` du nœud avec `rpcauth=`.
3. Utilisez `tcashminer_solo.conf` (`start_solo.bat` sous Windows, `./start.sh tcashminer_solo.conf` sous Linux).

Le mineur demande un nouveau modèle de bloc au nœud toutes les 2 secondes et envoie chaque bloc trouvé avec
`submitblock`. `solo: BLOCK ACCEPTED height N` dans le journal signifie que le nœud a pris le bloc. Tant que le nœud
n'est pas synchronisé, il répond « not synced » et le mineur attend.

## Options

Chaque option se donne en ligne de commande (`--clé valeur`) ou en ligne `clé=valeur` dans le fichier de configuration.

| Option | Rôle |
|---|---|
| `-o`, `--pool URL` | URL stratum `stratum+tcp://hôte:port` ; à répéter pour le secours. `http://hôte:port` = solo sur ce nœud |
| `-u`, `--user ADRESSE.RIG` | votre adresse TCASH et le nom du worker (pool) |
| `-p`, `--pass X` | mot de passe de pool, en général `x` |
| `--solo http://hôte:port` | minage en solo sur un nœud TCASH |
| `--rpcauth user:pass` | identifiants RPC du nœud (authentification par cookie) |
| `--gpus 0,1` ou `all` | cartes utilisées (numéros comme dans `nvidia-smi`) |
| `--instances N` | instances de solveur par carte ; `0` = mesuré automatiquement (défaut) |
| `--stats S` | secondes entre deux lignes de vitesse (défaut 60) |
| `--log FICHIER` | écrit aussi le journal dans FICHIER |
| `--status-file FICHIER` | état JSON (Sol/s par carte et bus PCI, parts, blocs, durée) réécrit à chaque période de stats |
| `--config FICHIER` | fichier de configuration (défaut `tcashminer.conf` à côté de l'exécutable) |
| `--test` | contrôles CPU (BLAKE3, SHA-256, vecteurs officiels) puis chaque carte avec les vecteurs |
| `--bench [S]` | mesure des Sol/s pendant S secondes |

## Compilation

Voir [BUILD.md](BUILD.md).

## Licence

TCashMiner dans son ensemble est distribué sous **GNU General Public License v3.0** ([LICENSE](LICENSE)), car ses
noyaux GPU viennent du solveur CUDA Equihash de djezo (nheqminer, GPL-3.0) adapté par les développeurs de TCASH.
Le code hôte (stratum, solo, contrôles) est aussi disponible sous Apache License 2.0 ([NOTICE](NOTICE)).
Les parties tierces et leurs licences sont listées dans [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Logiciel fourni tel quel, sans garantie. Le minage consomme beaucoup d'énergie : surveillez la température de vos cartes.
