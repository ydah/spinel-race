# spinel-race 設計書（目標の構成）

- 状態: 提案（2026-12-20）
- 対象読者: spinel-race と、フォーク版 Spinel のフックを変更する開発者
- 関連文書: [ROADMAP.md](ROADMAP.md)（いつ何を作るか）、[docs/design.md](docs/design.md)（現在の設計）、[docs/r0.md](docs/r0.md)（TSan を選んだ根拠）、[docs/spinel-workarounds.md](docs/spinel-workarounds.md)（回避策の一覧）

## 要約

spinel-race は、Spinel でコンパイルした Ruby プログラムのデータ競合を ThreadSanitizer（TSan）で見つける道具である。スレッドの実行順を記録して、同じ順で再生することもできる。この文書は、Ruby の並行性バグを見つける道具として最も強い状態にするための構成を決める。

構成の要点は次の 3 つである。

1. 上流の Spinel に置くのは、バージョン番号つきの小さなフックと、スケジューラのポリシー API だけにする。解析はすべて spinel-race 側に置く。
2. spinel-race を、観測コア・解析エンジン・スケジュール制御・CLI の 4 層に分ける。エンジンとポリシーは差し替えられるようにする。TSan は既定のエンジンとして残し、TSan を使うという R0 の決定は変えない。
3. 報告はすべて Ruby の言葉で書き、再生できるスケジュールを必ず添える。新しい機能は、Spinel のスレッドテストと評価用のベンチマークで誤報が出ないと確かめてから既定で有効にする。

## 1. 目的と範囲

### 1.1 「最強」を 6 つの指標で測る

強さを議論できるように、次の 6 つの指標で測る。目標値と期日は ROADMAP.md に置き、この文書には指標を上げるための仕組みを書く。

| 指標 | 測るもの |
|---|---|
| 見つける力 | 既知のバグを集めたベンチマーク（§8）で、決めた予算の中で見つけた割合 |
| 誤報のなさ | 競合のないプログラムに出た報告の数 |
| 再現 | 報告のうち、添えたスケジュールで同じ報告が再び出る割合 |
| 説明 | 報告を読んで、直す場所と直し方が分かるか |
| 速さ | 1 回の実行の固定費、計装による遅さ、1 秒あたりに試せるスケジュールの数 |
| 使える範囲 | 上流の Spinel で動くか。対応する OS、CPU、コンパイラー |

### 1.2 範囲

この設計が扱うのは、次のものである。

- データ競合、デッドロック、原子性違反の検出
- スケジュールの探索、再生、最小化
- 報告と、CI との連携

原子性違反は、ひと続きで実行されるはずの操作の途中に、別のスレッドの操作が割り込むバグを指す。

次のものは扱わない。

- Ractor。Spinel にない。
- 同じスレッドの Fiber どうしの競合。Fiber は並列に実行されないので、TSan の上ではそのスレッドと同じものとして扱う（docs/design.md）。
- Spinel ランタイム内部の競合。上流には、ランタイムを `-fsanitize=thread` でビルドする `make tsan-archive` がある。
- FFI と C 拡張の中で起きる競合。
- Windows、wasm32、newlib。TSan が Windows に対応しておらず、wasm32 と newlib にはスレッドがない。

### 1.3 用語

| 用語 | 意味 |
|---|---|
| データ競合 | 2 つのスレッドが同じ場所にアクセスし、少なくとも一方が書き込みで、2 つの間に同期による前後関係がないこと |
| 誤報 | 競合がないのに出た報告（false positive） |
| happens-before（HB） | Mutex、Queue、join などの同期で決まる、操作の前後関係 |
| サイト | 計装したアクセスやメソッド定義の位置。`sp_acc_sites[]` の 1 要素で、`"file:line"` で表す |
| スイッチポイント | ポリシーのもとで、スレッドを切り替えてよい箇所 |
| ポリシー | `SPINEL_SCHED=NAME[:ARG]` で選ぶ方式。スイッチポイントごとに、切り替えるかどうかと、次に実行するスレッドを決める |
| replay 文字列 | 1 回の実行でポリシーがした選択を、1 選択 1 文字で並べたもの |
| 保留中の操作 | スイッチポイントで止まっているスレッドが、再開したら次に行う操作 |
| 共有ビット | オブジェクトに別のスレッドから到達できるようになったことを示す、`sp_gc_hdr` の 1 ビット |
| reads-from | 読み込みと、その読み込みが読んだ値を書いた書き込みの組 |
| ブリッジ | フックを定義して TSan などに渡すオブジェクト。今は `src/race.c` から作る `build/race.o` |
| フォーク版 Spinel | フックを載せたブランチを持つ [ydah/spinel](https://github.com/ydah/spinel) |
| 上流 | [matz/spinel](https://github.com/matz/spinel) |

## 2. 現在の構成

### 2.1 部品

spinel-race は、フォーク版 Spinel のフックと、このリポジトリのブリッジとドライバーでできている。

| 部品 | 場所 | 役割 |
|---|---|---|
| イベントフック | フォーク版の `lib/sp_event.h`。`make event-hooks-archive` で `libspinel_rt_mt_ev.a` を作る | スレッドの生成・切り替え・開始・終了・join、Mutex、Queue、ConditionVariable、割り当て、trap、割り込み、I/O の各時点で `sp_hook_*` を呼ぶ |
| アクセスフック | `--instrument=access` と `lib/sp_access.h` | 共有されうるメモリへのアクセスの直前に `sp_acc_read`/`sp_acc_write(addr, site)` を、メソッドの出入りで `sp_acc_enter`/`sp_acc_leave` を呼ぶ |
| 共有ビット | `sp_gc_hdr` の `shared` | ほかのスレッドから到達できるオブジェクトへのアクセスだけを記録する |
| ポリシー | `SPINEL_SCHED` と `sp_sched_register_policy` | ワーカー 1 つで実行し、スイッチポイントごとの選択をポリシーが決め、選択を 1 文字ずつ記録する |
| ブリッジ | `src/race.c`（509 行） | フックを定義して TSan に渡す。Ruby の言葉で報告を出す。`pct` ポリシーを追加する |
| ドライバー | `bin/spinel-race`（sh） | `--instrument=access` でコンパイルし、ブリッジ・フック版ランタイム・TSan とリンクする |

### 2.2 ビルドと実行の流れ

`bin/spinel-race prog.rb` は、プログラムを `--instrument=access` で C に変換し、`-DSP_EVENT_HOOKS` を付けてコンパイルする。このとき `-fsanitize=thread` は付けない。リンクのときだけ `-fsanitize=thread` を付けて、フック版ランタイム、ブリッジ、TSan のランタイムをリンクする。こうすると TSan は、ブリッジが明示的に伝えたアクセスと同期だけを見る。

```mermaid
flowchart LR
  rb["prog.rb"] --> c["prog.c<br>(spinel --instrument=access -c)<br>sp_acc_read/write の呼び出しと sp_acc_sites"]
  c --> obj["prog.o<br>(clang -DSP_EVENT_HOOKS)"]
  obj --> ld["リンク<br>(-fsanitize=thread)"]
  rt["libspinel_rt_mt_ev.a<br>sp_hook_* を呼ぶ"] --> ld
  br["build/race.o<br>ブリッジ"] --> ld
  ld --> bin["prog"]
  bin --> rep["Ruby の言葉の報告<br>終了コード 66"]
```

### 2.3 Ruby の意味を TSan に写す方法

現在のブリッジは、次のように写している（docs/design.md、src/race.c）。

- Ruby のスレッド 1 本に TSan の fiber を 1 つ割り当てる。ワーカーがスレッドを切り替えると、同期なしで fiber を切り替える。同じワーカーで順に実行された 2 本のスレッドも、順序のないものとして扱われる。
- すべてのコンテキストで、ランタイムのロックやアトミック操作から TSan が推論する同期を無視する。HB は Ruby の同期イベントからだけ作る。対象は Thread.new、join と value、Mutex、Queue、ConditionVariable、trap、割り込み、パイプやソケットを通るデータである。
- アクセスは、サイト番号を PC として TSan に渡す。報告のコールバックが、番号を `file:line` に変換する。
- 再利用されたヒープの領域は、`__tsan_java_free` と `__tsan_java_alloc` で新しいメモリとして扱う。
- TSan のオプションをいくつか変えている。`report_mutex_bugs=0`、`handle_segv=0`、`die_after_fork=0`、`report_signal_unsafe=0` などで、理由は docs/spinel-workarounds.md の W3、W5、W6、W7 にある。

### 2.4 現在の限界

コードと文書を読んで分かった限界を、5 つに分けて挙げる。§5 の設計は、主にこれらを解決するためのものである。

#### 見逃しにつながるもの

- Struct のメンバーと、レシーバが変数でも定数でもない呼び出し（`obj.items << x` など）は計装していない（フォーク版の docs/internals/access.md）。
- 式の中で共有オブジェクトにストアした値は、次の `Thread.new` か `Queue#push` まで共有ビットが立たない（同）。その間のアクセスは記録されない。
- Queue の順序をキュー単位で扱っている。pop は、同じキューへの先行するすべての push の後に順序づけられる。そのため Queue を介した競合を見逃すことがある。誤報は出ない（docs/design.md）。
- 競合は、2 つのアクセスが同じ実行に現れたときだけ報告される。

#### 扱いがそろっていないもの

Array は要素ごとのアドレスで扱うが、Hash は 1 つのアドレスで扱う。そのため、別々のキーにだけアクセスするスレッドどうしも報告される。Array と同じ考え方なら、すでにあるキーの値を読み書きするときは要素ごとに扱い、キーの追加と削除だけを Hash 全体への書き込みにすることになる。

#### スケジュール

ポリシーのもとでは、記録したアクセスがすべてスイッチポイントになる。ブリッジの `sp_acc_read`/`sp_acc_write` が `sp_sched_point()` を呼ぶからである。その結果、replay 文字列の長さはアクセスの数にほぼ比例する。

replay 文字列は環境変数で渡す。Linux は、環境変数 1 つの長さを `MAX_ARG_STRLEN` で 32 ページまでに制限している。4 KiB ページなら 128 KiB である。選択がおよそ 13 万回を超える実行は、今の形式では再生できないと推定する。

ほかに、次の限界がある。

- 1 回の選択の候補は 62 個まで（`SP_SCHED_MAXN`）。実行可能なスレッドが 62 本を超えると、63 本目以降はその時点で選べない。
- replay が実行と食い違うと、終了コード 70 で止まる。食い違いを許して続けるモードがないので、スケジュールを縮める処理（最小化）を作れない。
- PCT（Probabilistic Concurrency Testing）は、スレッドにランダムな優先度を付けて高いものから実行し、決めた数の点でそのとき実行中のスレッドの優先度を下げる方式である。今の実装は、優先度を下げる点を、最初の STEPS 個（既定 64）のスイッチポイントから選ぶ。README の計測では、`bench/check_then_act.rb` のバグを出したシードは 1000 個中、`random` が 330 個、`pct:SEED:3:16` が 184 個だった。この組み合わせでは、PCT が random を下回っている。
- `spin test --race --schedules=N` は、スケジュールを 1 つずつ順に実行する。そのたびに起動の時間がかかる。

#### 報告

報告に出るのは、2 つのアクセスの行、それぞれのスレッドを作った `Thread.new` の位置、通ったメソッドの `def` の位置である。どの変数か、どのクラスのオブジェクトか、どこで割り当てたか、どのロックを持っていたか、どこから呼んだか、スレッドの名前（`Thread#name`）は出ない。

出力はテキストだけで、機械が読める形式がない。報告を抑える方法は TSan の抑制しかなく、Ruby の位置では指定できない。

#### 速さと運用

README は、TSan の起動に約 2 秒、そのあと約 10 倍の時間と約 4 倍のメモリがかかると書いている。これは古いピン（7d05e0575）で、macOS で測った値である。フォーク版の docs/race.md は、25〜80 倍遅く、3〜4 倍のメモリと書いている。数字が食い違っていて、どちらが今の値かは測り直さないと分からない。

README の表では、素のビルドで 0.00〜0.02 秒の 3 本が、検出器では 1.88〜2.44 秒になっている。そのため、短いプログラムでは起動の固定費が時間のほとんどを占める。`bm_threaded_render.rb` は素で 0.33 秒、検出器で 3.10 秒である。起動の約 2 秒を引くと、定常の遅さは約 3 倍になる。ただし、起動の時間がプログラムによらず同じかは測っていないので、この 3 倍は推定である。

ほかに、次の点がある。

- `tools/overhead.sh` は `/usr/bin/time -l` を使う。BSD の `time` のオプションなので、Linux ではこのままでは動かない。
- 割り当てのたびに `sp_hook_alloc` が `__tsan_java_free` と `__tsan_java_alloc` を呼び、アクセスのたびに `__tsan_ignore_thread_end` と `__tsan_ignore_thread_begin` を呼ぶ。どちらもコストは測っていない。
- フックは上流になく、9 本のブランチに分かれている。各ブランチは 1 つ前のブランチの上に作ってある。`make check-hooks` は、ファイル名や文字列を grep してフックの有無を判断している。
- ブリッジの表には上限がある。終わったスレッドの TSan fiber は解放しない。ファイルの同期用の表は 4096 個、パイプの組の表は 1024 個の記述子、PCT の優先度の表は 4096 スレッドまでである。

## 3. 設計の方針

この設計の判断は、次の 6 つの方針に従う。

1. 上流に置くのは、フック、計装、スケジューラのポリシー API だけにする。上流の master には、2026-12-12 から 12-20 までの 9 日間に、PR のマージが 1 日 103〜209 件入った。フォーク版のパッチは 67 ファイルに 2,436 行を追加するもので、すでに 7 ファイルが上流と衝突する（ROADMAP.md の §2.2）。パッチが大きいほど上流に追従する手間が増えるので、解析は spinel-race 側に置く。
2. フックにバージョン番号と機能ビットを付け、ブリッジが起動時に確かめる。grep による検出はやめる。
3. 誤報ゼロを守る。新しい計装やエンジンはまずオプションとして入れ、T5（Spinel のスレッドテスト）とベンチマークで誤報が出ないと確かめてから既定にする。
4. 報告には、Ruby の位置と名前、再生できるスケジュールを必ず付ける。
5. エンジンとポリシーは差し替えられるようにする。ただし、TSan だけを使う既定の構成は、今より遅くしない。
6. 速くする前に測る。どの対策を選ぶかは、測定した内訳で決める。

## 4. 目標の構成

### 4.1 全体像

spinel-race を 4 つの層に分ける。

- 観測コアは、フックを受けて、スレッドのコンテキスト、保留中の操作、サイトを管理する。
- 解析エンジンは、観測コアから受けたイベントで、競合やデッドロックの候補を見つける。
- スケジュール制御は、ポリシーとして、スイッチポイントでの選択を決める。
- CLI は、ビルド、並列実行、最小化、形式の変換、オフラインの解析を受け持つ。

```mermaid
flowchart TB
  subgraph SP ["上流の Spinel"]
    CG["codegen<br>アクセスの計装とサイト情報表"]
    RT["runtime<br>イベントフックとポリシー API"]
    SA["analyzer<br>静的解析（脱出解析とロックセット）"]
  end
  subgraph BR ["ブリッジ（race.o / sched.o）"]
    OC["観測コア<br>スレッドのコンテキスト、保留中の操作、サイト"]
    E1["E1 TSan"]
    E2["E2 ロック順序"]
    E3["E3 トレース記録"]
    E4["E4 原子性"]
    SC["スケジュール制御<br>pct, pos, race, deadlock, shrink, explore"]
    RM["報告モデル"]
  end
  subgraph CL ["CLI"]
    RUN["並列実行と fork サーバー"]
    MIN["最小化"]
    PRED["予測（オフライン）"]
    EXP["探索のドライバー"]
    OUT["出力: text, JSON Lines, SARIF"]
  end
  CG --> OC
  RT --> OC
  SA -.-> CG
  OC --> E1 & E2 & E3 & E4
  OC <--> SC
  E1 & E2 & E4 --> RM
  E3 --> PRED
  RM --> OUT
  RUN --> SC
  MIN --> SC
  EXP <--> SC
  PRED --> SC
```

### 4.2 競合検出モードとスケジュール探索モード

実行のモードを 2 つに分ける。

競合検出モードは、今と同じく TSan とリンクし、少ない数のスケジュールで競合を報告する。スケジュール探索モードは TSan とリンクしない。フックは、スイッチポイントと保留中の操作の記録にだけ使う。そのうえで、例外、終了コード、デッドロックといったプログラムの失敗を、多くのスケジュールで探す。

分ける理由は 2 つある。1 つ目に、データ競合のないプログラムにも、スレッドの順序で起きるバグがある。JVM 向けの Fray は、データ競合のないプログラムを対象に、スケジュールを制御してテストを繰り返し実行する道具である。Fray は、Kafka と Lucene と Guava の既存のテストで、実際の並行性バグを 18 件見つけた。2 つ目に、TSan のコストが探索の回数を制限する。TSan を外せば、同じ時間でより多くのスケジュールを試せる。

このため、ブリッジは 2 つの成果物に分ける。`build/race.o` はすべての部品を含み、TSan を必要とする。`build/sched.o` はスケジュール制御と観測コアだけを含み、TSan を必要としない。

### 4.3 ソースの配置

```
src/
  core/      ctx.c pending.c sites.c dispatch.c   観測コア
  engine/    tsan.c lockorder.c trace.c atomicity.c
  sched/     pct.c pos.c race_pair.c deadlock.c shrink.c explore.c
  report/    model.c text.c jsonl.c suppress.c
  race.c     互換のため残す。core と engine/tsan.c を呼ぶだけにする
cli/
  spinel-race.rb     Spinel でコンパイルする CLI
tools/
  predict/           オフラインの予測エンジン
  overhead.sh        Linux と macOS の両方で動くようにする
bench/               評価用のベンチマーク（D7 で置き場所を決める）
```

## 5. 部品ごとの設計

### 5.1 上流の Spinel に置くもの

#### 5.1.1 バージョン番号と機能ビット

`lib/sp_event.h` と `lib/sp_access.h` にバージョン番号を置き、ランタイムと生成したプログラムがその値を持つようにする。

```c
/* lib/sp_event.h */
#define SP_EVENT_ABI 2
enum {
  SP_EVCAP_THREAD    = 1 << 0,  /* create, switch, begin, end, join */
  SP_EVCAP_SYNC      = 1 << 1,  /* Mutex, Queue, ConditionVariable */
  SP_EVCAP_ALLOC     = 1 << 2,
  SP_EVCAP_TRAP      = 1 << 3,
  SP_EVCAP_INTERRUPT = 1 << 4,
  SP_EVCAP_IO        = 1 << 5,
  SP_EVCAP_QCLEAR    = 1 << 6,  /* 新設: sp_hook_queue_clear */
  SP_EVCAP_TNAME     = 1 << 7,  /* 新設: sp_hook_thread_name */
};
extern const int sp_event_abi;            /* ランタイムが定義する */
extern const unsigned long sp_event_caps; /* 同上 */

/* lib/sp_access.h */
#define SP_ACCESS_ABI 2
extern const int sp_access_abi;           /* 生成した C が定義する */
```

ブリッジはコンストラクターでこれらの値を読む。足りなければ、何が足りないかを書いて終了コード 2 で止まる。`make check-hooks` は grep をやめ、ヘッダーを include して `#if SP_EVENT_ABI < 2` を確かめる小さな C ファイルをコンパイルする方式に変える。

#### 5.1.2 サイト情報表

今の `sp_acc_sites[]` は、`"file:line"` の文字列だけを持つ。報告に変数名とクラス名を出すため、同じ添字で引ける情報表を追加する。古い表は互換のために残す。

```c
typedef struct sp_acc_site_info {
  const char *file;     /* "counter.rb" */
  int line, col;
  unsigned char kind;   /* SP_ACC_K_IVAR, _GVAR, _CVAR, _CELL, _ELEM, _HASH, _STRUCT,
                           _CALL, _DEF, _SYNC, _NEW */
  const char *name;     /* "@count", "$last", "<<", "incr" */
  const char *owner;    /* 型推論で決まったクラス名。決まらなければ NULL */
} sp_acc_site_info;
extern const sp_acc_site_info sp_acc_site_infos[] __attribute__((weak));
```

`owner` は、Spinel の型推論が静的に決めたクラスである。レシーバの型が 1 つに決まらないサイトでは NULL にし、報告ではクラス名を出さない。

#### 5.1.3 追加するフック

| フック | 呼ぶ場所 | 使い道 |
|---|---|---|
| `sp_hook_thread_name(t, name)` | `Thread#name=` | 報告にスレッド名を出す |
| `sp_acc_sync(obj, kind, site)` | 計装したプログラムが同期のメソッドを呼ぶ直前。対象は `Mutex#lock`、`#synchronize`、`Queue#push`、`#pop`、`ConditionVariable#wait`、`#signal`、`Thread#join` | 保留中の操作の記録、ロック順序のエンジン、報告に同期の位置を出す |
| `sp_acc_new(obj, site)` | `.new` で割り当てた直後 | 報告に割り当ての位置を出す |
| `sp_hook_queue_clear(q, n)` | `Queue#clear` | Queue の順序を要素ごとに扱う（§5.3.1） |
| `sp_hook_fiber_jump(from, to)` | Fiber のスタックをまたぐ longjmp | W7 の回避策（ブリッジでの longjmp の再定義）をやめる |

`sp_acc_*` は `--instrument=access` のときだけ生成されるので、普通のビルドは変わらない。`sp_hook_*` は今と同じく、`SP_EVENT_HOOKS` のときだけ呼ばれる。

#### 5.1.4 スケジュールの記録をファイルにする

replay 文字列の長さの問題（§2.4）は、Spinel 側で直す。どのポリシーの選択も、Spinel の `sched_choose_ids` が記録しているからである。

- `SPINEL_SCHED=replay:@FILE` で、選択を FILE から読む。
- `SPINEL_SCHED_LOG=FILE` で、実行の終わりに選択を FILE に書く。例外で終わったときに限らず、毎回書く。
- FILE の形式は §6.1 の replay v2 とし、同じ選択の連続は `0*812` のように縮めて書く。

`replay:STRING` は今の形のまま残す。

#### 5.1.5 計装を広げる

| 対象 | 今 | 変更 |
|---|---|---|
| Hash の要素 | Hash 全体を 1 つのアドレスで扱う | すでにあるキーの値を読み書きするときは、エントリーのアドレスで扱う。キーの追加、削除、再ハッシュは Hash への書き込みにする。Array の扱いにそろえる |
| Struct のメンバー | 計装しない | メンバーのアドレスで扱う |
| レシーバが式の呼び出し | 計装しない | レシーバを一時変数に入れてから計装する |
| 式の中のストア | 次の Thread.new か push で共有ビットを立てる | ストアした時点で立てる |
| 名前を実行時に決める ivar（`instance_variable_set` など） | 【要確認】 | 表の要素のアドレスで扱う |

#### 5.1.6 上流へのパッチを小さく保つ

上流のコード生成の部分は、変更が多い。フォークの起点（08c8b127、2026-12-11）と 2026-12-20 の master を比べた。追加と削除を合わせると、`src/codegen_stmt.c` は 7,234 行、`src/codegen_expr.c` は 2,271 行が変わっていた。計装のコードを既存の関数のあちこちに入れると、上流が変わるたびに衝突する。そこで、次のようにする。

- 計装の本体は新しいファイル `src/codegen_access.c` に置き、既存の emitter には 1 行の呼び出しだけを入れる。
- `BOPF_WRITES_RECV` を `src/builtin_ops.c` の各行に書き込むと、上流がその行を変えるたびに衝突する。レシーバを書き換える組み込みメソッドは別の表に持ち、表の漏れはフォーク版にある `tools/writes_recv_check.rb` で CI が検出する。
- フックの動作を確かめるテストを上流のテストに入れる。対象は `test/event_hooks`、`test/sched_policy`、`test/instrument_access`、`test/race` である。上流の変更でフックが動かなくなったら、上流の CI が失敗するようにする。

### 5.2 観測コア

#### 5.2.1 スレッドのコンテキスト

`struct sr_thread` を次のように広げる。

```c
typedef struct sr_ctx {
  void *fiber;          /* TSan の fiber（競合検出モードのときだけ使う） */
  int ignoring;
  long depth;           /* 開いているメソッドのフレームの数 */
  uint32_t id;          /* 0 がメインスレッド。表の添字に使う */
  const void *rt;       /* ランタイムのスレッド。ポリシーに渡る id と同じ値 */
  char name[64];
  sr_pending pending;   /* 保留中の操作（§5.2.2） */
  sr_lockset held;      /* 持っている Ruby の Mutex（ロック順序と報告に使う） */
} sr_ctx;
```

ポリシーが受け取る `ids` は、ランタイムの `sp_thread *` である。メインスレッドは `&g_main_thread` になる。ブリッジは `sp_hook_thread_create(t, data, ...)` で `t` とコンテキストを対応づけ、表にない id はメインスレッドとみなす。

#### 5.2.2 保留中の操作

スイッチポイントで止まっているスレッドが次に何をするかを、ブリッジが知っておく。これが、衝突を考えたスケジューリング（§5.4.2）と、競合を狙うポリシー（§5.4.3）の前提になる。

記録は単純である。`sp_acc_read`/`sp_acc_write` は、TSan にアクセスを伝える前に `sp_sched_point()` を呼ぶ。そこで、`sp_sched_point()` を呼ぶ直前に、保留中の操作として種類と場所とサイトを書いておく。同期の操作は、§5.1.3 の `sp_acc_sync` で同じように記録する。まだ一度も実行されていないスレッドや、`Thread.pass` で止まったスレッドの保留中の操作は UNKNOWN とする。

```c
typedef struct sr_pending {
  uint8_t kind;        /* NONE, UNKNOWN, READ, WRITE, LOCK, UNLOCK, PUSH, POP,
                          WAIT, SIGNAL, JOIN, SPAWN */
  const void *addr;    /* アクセスの場所か、同期オブジェクト */
  int site;
} sr_pending;
```

2 つの保留中の操作は、次のどれかに当たるとき衝突するとみなす。

- 同じ場所へのアクセスで、少なくとも一方が書き込みである。
- 同じ同期オブジェクトへの操作である。
- どちらかが UNKNOWN である。

#### 5.2.3 既定の構成を速いままにする

既定では、エンジンは TSan だけである。このとき `sp_acc_read` は、今と同じ処理を関数表を使わずに行う。ほかのエンジンが有効なときだけ、エンジンの表を順に呼ぶ。どのエンジンを使うかは、起動時に一度だけ決める。

```c
SR_API void sp_acc_read(const void *addr, int site) {
  sr_ctx *c = sr_cur();
  c->pending = (sr_pending){ SR_READ, addr, site };
  sp_sched_point();                      /* ポリシーがなければすぐ戻る */
  if (__builtin_expect(sr_only_tsan, 1)) { sr_tsan_read(c, addr, site); return; }
  sr_dispatch_access(c, addr, site, 0);
}
```

### 5.3 解析エンジン

エンジンは同じ形の関数表を持ち、観測コアから呼ばれる。使うエンジンは `SPINEL_RACE_ENGINES=tsan,lockorder` のように選び、既定は `tsan` とする。

```c
typedef struct sr_engine {
  const char *name;           /* "tsan", "lockorder", "trace", "atomicity" */
  void (*init)(void);
  void (*access)(sr_ctx *, const void *addr, int site, int write);
  void (*acquire)(sr_ctx *, const void *sync, int kind);
  void (*release)(sr_ctx *, const void *sync, int kind);
  void (*thread)(sr_ctx *, int event, sr_ctx *other);
  void (*alloc)(void *p, size_t n);
  void (*fini)(void);
} sr_engine;
```

#### 5.3.1 E1: TSan（既定）

§2.3 の写し方は保ち、次の 3 つを加える。

1 つ目は割り当ての位置である。`sp_acc_new` で、オブジェクトと割り当ての位置を表に記録しておく。報告のときに `__tsan_get_report_loc` でヒープブロックの先頭を得て、その表を引く。

2 つ目は、Queue の順序を要素ごとに扱うオプション（`SPINEL_RACE_QUEUE=element`）である。push と pop のフックは、どちらもキューのロックの中で呼ばれる（フォーク版の docs/internals/events.md）。ブリッジがキューごとに push と pop の通し番号を数えれば、FIFO なので k 番目の pop を k 番目の push に対応づけられる。`Queue#clear` で数がずれるので、`sp_hook_queue_clear` で消えた要素の数を受け取る。同期に使うアドレスは `(キュー, 番号)` のハッシュで決める。ハッシュが衝突しても順序が増えるだけで、誤報にはならない。今の I/O の表と同じ考え方である。これを既定にするかどうかは未決とする（§10 の D3）。

3 つ目は Ruby の Mutex の写し方で、これも未決とする（D2）。今は HB の注釈（`AnnotateHappensBefore`/`After`）で写している。TSan の mutex の注釈 API（`__tsan_mutex_pre_lock` など）に写すと、2 つのアクセスのそれぞれで持っていたロックが報告に出るうえ、TSan のロック順序の検出も使える。ただし、同期を無視しているコンテキストとの組み合わせや、W3 のようなランタイムのロックとの干渉を確かめる必要がある。

#### 5.3.2 E2: ロック順序（デッドロックの可能性）

実際には止まらなかった実行からでも、ロックを取る順序の食い違いを見つける。

各スレッドは、持っている Mutex の並び（`held`）を持つ。スレッド T が Mutex m を取るとき、持っている各 h について辺 h→m をグラフに追加し、T と、h と m を取った位置と、ほかに持っていたロックを記録する。実行の終わりに長さ 2 と 3 の閉路を探し、次のものを捨てる。

- 同じスレッドの辺だけでできている閉路
- すべての辺が、共通のロック（ゲートロック）を持った状態で作られた閉路
- 辺の間に、スレッドの開始と join による前後関係がある閉路

残った閉路を「デッドロックの可能性」として報告し、`deadlock` ポリシー（§5.4.3）で実際に止まる順序を作れるかを試す。止まる順序を作れたものは「確認済み」とする。この組み合わせは、Goodlock と DeadlockFuzzer の考え方に沿っている。

`ConditionVariable#wait` は Mutex を手放して取り直すので、待っている間は `held` から外す。実際に止まったときは、Spinel のランタイムが検出する。join で待っている間に実行可能なスレッドがなくなると、ランタイムは `ThreadError` を送出する（lib/sp_sched.c）。メッセージは "deadlock detected: no runnable thread" である。E2 の役割は、実際に止まる前の可能性を見つけることである。

#### 5.3.3 E3: トレースの記録と予測（オフライン）

1 回の実行の記録から、別の順序なら起きた競合を推論する。

HB による検出は、観測した同期の順序を固定して考えるので、ロックを取る順が入れ替わったときにだけ起きる競合を見逃す。たとえば次の実行を考える。スレッド A は `@x` に書いてから、Mutex を取って放す。スレッド B は、そのあとで同じ Mutex を取って放してから、`@x` を読む。HB は、A の書き込みと B の読み込みに順序があるとみなす。しかし、2 つのクリティカルセクションの中に互いに衝突するアクセスがなければ、B が先にロックを取る実行もありうる。その実行では、2 つのアクセスは競合する。WCP（Weak Causal Precedence）は、こうしたクリティカルセクションの順序の入れ替えまで考えて競合を見つける。SyncP（sync-preserving race の予測）は、同期の順序を保ったまま、連続していないアクセスの組の競合も見つける。2 つは見つける競合の種類が違うので、どちらから作るかは未決とする（D6）。

トレースは、ポリシーのもと（ワーカー 1 つ）で実行したときだけ記録する。このときはすべてのイベントに一つの順序がつくので、予測に必要な「観測した実行の順序」がそのまま得られる。形式は §6.2 に書く。

予測した競合は、そのままでは失敗にしない。`race` ポリシー（§5.4.3）で、2 つのアクセスが続けて起きる順に実行する。実際に起こせたものを「確認済み」として報告する。

#### 5.3.4 E4: 原子性違反

Ruby のコードでは、`synchronize` のブロックを 2 つに分けたために、読んだ値を書き戻すまでの間に別のスレッドが割り込むことがある。

```ruby
def deposit(n)
  b = @lock.synchronize { @balance }
  @lock.synchronize { @balance = b + n }   # 間に別のスレッドの deposit が入ると、その分が消える
end
```

どのアクセスもロックの中にあるのでデータ競合ではなく、E1 では見つからない。Lu ら（ASPLOS 2008）は、調べたデッドロック以外の並行性バグのほとんどが、原子性違反か順序違反だったと報告している。

E4 が候補として記録するのは、メソッドの 1 回の呼び出しの中で起きる次の順の操作である。スレッド T が、ロック m のクリティカルセクション C1 で場所 x を読む。m を放したあと、同じ m の別のクリティカルセクション C2 で x に書く。さらに、ほかのスレッドが m の中で x に書くことが観測されている。候補は、C1 と C2 の間にほかのスレッドの書き込みを入れるスケジュールで確かめる。これは AtomFuzzer の考え方である。

### 5.4 スケジュール制御

#### 5.4.1 今のポリシー API の上に作る

Spinel のポリシー API（`sp_sched_policy`）は、`choose(n, kind)` と、スレッドの id を受け取る `choose_threads` を持つ。選択は Spinel が 62 進の 1 文字で記録する。新しいポリシーはすべてブリッジが登録する。ポリシーのために Spinel 側で変えるのは、§5.1.4 の記録の形式だけである。どのポリシーの選択も Spinel が記録するので、どのポリシーで見つけたバグも `replay` で再生できる。

#### 5.4.2 保留中の操作をポリシーに使う

保留中の操作が分かると、ポリシーは、2 つのスレッドが次に行う操作が同じ場所や同じ同期オブジェクトに関わるかどうかを、判断に使える。POS（Partial Order Sampling）は、実行した操作と衝突する操作の優先度だけを引き直す。`race` ポリシーは、狙ったサイトの操作が保留中になったスレッドを止めておく。

ただし、衝突しない時点の切り替えを単純に省くことはしない。実行中のスレッドが次に行う操作と、待っているスレッドが次に行う操作が衝突しなくても、待っているスレッドがそのあとに行う操作とは衝突しうる。その順序は、今切り替えたときにしか作れない。切り替えを安全に減らすには、DPOR（dynamic partial order reduction）のように、結果が同じになる実行順を見分けて省く仕組みが要る。切り替えを減らす処理は、Phase 4 の網羅的な探索（`explore`）で扱う。

PCT の STEPS は、1 回の実行に現れるスイッチポイントの数に近い値にするのがよい（src/race.c の注釈）。STEPS を省いたときは、前回同じプログラムを実行したときに数えた、スイッチポイントの数を使う。replay 文字列が長くなる問題は、replay v2 で同じ選択の連続を縮めて解決する。

#### 5.4.3 ポリシーの一覧

| 名前 | 動き | 必要なもの | 時期 |
|---|---|---|---|
| `random:SEED` | 今のまま（Spinel） | — | 済 |
| `replay:STRING`、`replay:@FILE` | 記録した選択で実行し直す（Spinel） | §5.1.4 | Phase 1 |
| `shrink:@FILE` | FILE の選択に従い、選択が尽きたり範囲外だったりしたら 0 を選ぶ。食い違いを許す replay | — | Phase 1 |
| `pct:SEED[:DEPTH[:STEPS]]` | 今の PCT。STEPS を省くと、前回の実行で数えたスイッチポイントの数を使う | — | Phase 2 |
| `pos:SEED` | POS。保留中の操作ごとに乱数の優先度を付けて最も高いものを実行し、実行した操作と衝突する操作の優先度を引き直す | 保留中の操作 | Phase 2 |
| `race:A,B[:ORDER]` | サイト A と B の競合を起こす。一方のスレッドを A の手前で止め、もう一方が同じ場所で B に来たら、ORDER の順で実行する | 保留中の操作 | Phase 2 |
| `deadlock:...` | E2 の閉路の順でロックを取らせる | `sp_acc_sync` | Phase 3 |
| `explore:@PLAN` | PLAN の選択に従ったあと既定の選択を続け、各選択点の種類、候補の数、候補の保留中の操作をファイルに書く。CLI が網羅的な探索に使う | 保留中の操作 | Phase 4 |
| `surw:SEED`、`rff:...` | SURW（Selectively Uniform Random Walk）と、reads-from の組を手がかりにする RFF（Reads-From Fuzzer）型の探索 | 保留中の操作、E3 の reads-from | Phase 4 |

`race` ポリシーは RaceFuzzer の考え方に従う。A の手前で止めたスレッドは、ほかのスレッドがすべて止まったり待ったりしているときだけ再開させ、どのスレッドも進めない状態を避ける。CLI の `confirm` は、2 つの順のそれぞれでプログラムを実行し、例外、終了コード、出力の違いを報告に付ける。

#### 5.4.4 最小化

失敗したスケジュールを、同じ失敗のまま、切り替えの少ないスケジュールに縮める。切り替えが少ないほど、どこで何が入れ替わったかを人が追いやすい。考え方は、Jalbert と Sen の trace simplification（FSE 2010）に近い。

手順は次のとおりである。

1. 失敗の指紋（§5.5.5）を記録する。
2. replay v2 の選択のうち、0 でないもの（切り替えた箇所）の集合から、delta debugging（失敗を保ったまま入力を少しずつ減らす手法）で取り除く候補を作る。
3. 候補を `shrink:@FILE` で実行する。選択を取り除くと実行の分岐が変わり、後の選択の位置がずれることがある。shrink は食い違いを許すので、実行は最後まで進む。
4. 同じ指紋の失敗が出た候補のうち、切り替えの数が最も少ないものを残す。実際に行われた選択は `SPINEL_SCHED_LOG` に書かれるので、それを次の候補の元にする。

結果は、残った切り替えを Ruby の言葉で並べて出す。たとえば「counter.rb:8 の読み込みのあとで、Thread.new at counter.rb:17 のスレッドに切り替えた」のように書く。

#### 5.4.5 並列実行と fork サーバー

`spinel-race hunt` は、スケジュールを CPU の数だけ並列に実行する。

それでも、短いテストでは起動の固定費が大部分を占める（§2.4）。たとえば、100 本のテストを 20 スケジュールずつ実行すると、起動だけで 100 × 20 × 2 秒 = 4,000 秒（約 67 分）かかる計算になる。

起動の時間の大半が TSan の初期化なら、fork サーバーを使って初期化を 1 回で済ませられる。fork サーバーは、TSan の初期化が終わったあと、プログラムの本体が始まる前に動く。パイプからスケジュールの指定を読み、`fork(2)` で子プロセスを作る。子は `SPINEL_SCHED` を設定してから処理を続け、親は子の終了を待って結果を返す。Spinel はワーカーを最初の `Thread.new` で起動するので、fork する時点のスレッドは 1 本のはずである。TSan が自分のスレッドを先に作っていないかは確かめる必要がある【要確認】。

起動の約 2 秒の内訳は、まだ測っていない。fork サーバーを作るのは、内訳を測って TSan の初期化が大半だと分かってからにする（ROADMAP.md の P0.8）。

### 5.5 報告

#### 5.5.1 報告のモデル

すべてのエンジンが、同じ構造の報告を作る。テキスト、JSON Lines、SARIF は、この構造から作る。

```c
typedef struct sr_access_rec {
  int site;
  int write;
  const sr_ctx *thread;
  int frames[16]; int nframes;      /* メソッドの def のサイト。内側から */
  const void *locks[8]; int nlocks; /* 持っていた Mutex */
} sr_access_rec;

typedef struct sr_report {
  int kind;                 /* DATA_RACE, DEADLOCK, ATOMICITY, PREDICTED_RACE */
  int confirmed;            /* 確認のポリシーで起こせたか */
  sr_access_rec acc[2];
  const char *object_class; /* "Counter" */
  const char *slot;         /* "@count"、"[]"、"Hash entry" */
  int alloc_site;           /* 分からなければ -1 */
  const char *hint;
  char fingerprint[17];
} sr_report;
```

#### 5.5.2 テキスト

既存の行は変えずに、行を追加する。`tools/race_test.sh` が `  write at FILE:LINE by` の形の行を読んでいるからである。

```
spinel-race: data race on @count of Counter
  write at counter.rb:8 by Thread.new at counter.rb:17
    in Counter#incr (counter.rb:7)
  previous write at counter.rb:8 by Thread.new at counter.rb:17
    in Counter#incr (counter.rb:7)
  object: Counter allocated at counter.rb:16 by the main thread
  locks held: none / none
  hint: two threads run this line with nothing ordering them (an update such as
        +=, ||= or << is a read and a write); hold one Mutex around it
  schedule: .spinel-race/schedules/counter-5e0c2a.sched
```

1 行目の末尾の `on @count of Counter` は、サイト情報表があるときだけ付ける。`grep '^spinel-race:'` で報告を数える既存の道具は、そのまま動く。メソッドの名前が分からないときは、今と同じ `in the method defined at FILE:LINE` を出す。

#### 5.5.3 JSON Lines

`SPINEL_RACE_REPORT=jsonl:FILE` で、1 つの報告を 1 行の JSON として書く。次の例は読みやすいように改行しているが、実際は 1 行である。

```json
{"schema":1,"kind":"data-race","confirmed":false,
 "fingerprint":"5e0c2a91d4b7f013",
 "object":{"class":"Counter","slot":"@count","allocated_at":{"file":"counter.rb","line":16}},
 "accesses":[
  {"op":"write","site":{"file":"counter.rb","line":8,"col":5},
   "thread":{"name":null,"created_at":{"file":"counter.rb","line":17}},
   "frames":[{"method":"Counter#incr","def":{"file":"counter.rb","line":7}}],
   "locks":[]},
  {"op":"write","site":{"file":"counter.rb","line":8,"col":5},
   "thread":{"name":null,"created_at":{"file":"counter.rb","line":17}},
   "frames":[{"method":"Counter#incr","def":{"file":"counter.rb","line":7}}],
   "locks":[]}],
 "hint":"two threads run this line with nothing ordering them ...",
 "schedule":{"policy":"random:7","file":".spinel-race/schedules/counter-5e0c2a.sched"}}
```

#### 5.5.4 SARIF

CLI が JSON Lines を SARIF 2.1.0 に変換する。SARIF は、解析ツールの結果を交換するための JSON の形式である。GitHub のコードスキャンは、ほかのツールが作った SARIF をアップロードすると、その結果を警告として表示する。対応は次のとおりにする。

| SARIF の項目 | 入れるもの |
|---|---|
| `ruleId` | `spinel-race/data-race` などの報告の種類 |
| `locations` | 1 つ目のアクセス |
| `relatedLocations` | 2 つ目のアクセスと、割り当ての位置 |
| `codeFlows` の `threadFlows` | 2 つのスレッドの流れ（フレームとアクセス） |
| `partialFingerprints` | §5.5.5 の行番号を含まない指紋 |

1 回のアップロードの件数には上限があるので、指紋で重複を除いてから変換する。

#### 5.5.5 重複除去、指紋、終了コード

指紋は 2 種類持つ。1 つは、報告の種類と 2 つのサイトの `file:line` を並べ替えてからハッシュしたもので、1 回の実行と `hunt` の中での重複除去に使う。もう 1 つは行番号を除き、ファイル名、変数名、メソッド名からハッシュしたもので、コードの行がずれても同じ値になる。SARIF にはこちらを使う。実行の終わりには、種類ごとの件数と重複を除いた件数をまとめて出す。

終了コード 66 は、今と同じく「報告があった」を表す。どの種類を失敗とするかは `--fail-on=race,deadlock` で選ぶ。既定は、データ競合と確認済みのデッドロックとする。予測しただけの競合と、確認していない原子性違反は、報告はするが失敗にはしない。TSan を使わないモードでは、ブリッジが終了の処理で 66 を返す。

#### 5.5.6 抑制

意図した競合を、Ruby の位置で抑制できるようにする。理由の記入を必須にし、抑制した件数を終了時に表示する。

```
# .spinel-race-suppressions
# 種類       サイト（1 つか 2 つ）                理由
race         lib/stats.rb:30                      近似の統計で、取りこぼしを許容する
race         lib/cache.rb:12,lib/cache.rb:20      起動時に一度だけ作る。重複して作っても結果は同じ
deadlock     lib/pool.rb:8,lib/pool.rb:20         【要確認】
```

### 5.6 CLI

| コマンド | 内容 |
|---|---|
| `spinel-race build prog.rb [-o OUT]` | 今の `bin/spinel-race prog.rb -o OUT` と同じ |
| `spinel-race run prog.rb [ARGS]` | 今の `--run` と同じ |
| `spinel-race hunt prog.rb --schedules=N --policy=P --jobs=J [--mode=race\|fuzz]` | N 個のスケジュールを並列に試し、報告と失敗をまとめる |
| `spinel-race replay prog.rb FILE` | 記録したスケジュールで実行し直す |
| `spinel-race minimize prog.rb FILE` | 同じ失敗のまま、切り替えの少ないスケジュールに縮める |
| `spinel-race confirm prog.rb --pair=A,B` | `race` ポリシーで 2 つの順を試し、結果の違いを示す |
| `spinel-race report --format=text\|sarif IN.jsonl` | 報告の形式を変える |
| `spinel-race predict TRACE` | 予測エンジン（Phase 3） |
| `spinel-race explore prog.rb --bound=K` | 切り替えの数を K までに限った網羅的な探索（Phase 4） |

CLI は Ruby で書き、Spinel でコンパイルする。Spinel のプロジェクトツール `spin` も同じ作り方で、フォーク版の Makefile は `tools/spin.rb` を `spinel` でコンパイルして `bin/spin` を作っている。こうすると CRuby なしで動く 1 つの実行ファイルになり、並列実行に使うスレッドを spinel-race 自身で検査できる。予測エンジンは大きなトレースを読むので、C で書く案と並べて未決とする（D5）。

成果物は次の場所に置く。

```
.spinel-race/
  schedules/   失敗したスケジュール（replay v2）
  reports/     報告（JSON Lines）
  traces/      E3 のトレース
  corpus/      探索で新しい reads-from の組を出したスケジュール
```

### 5.7 静的解析（Spinel のコンパイラーの中）

Spinel はプログラム全体の型を推論するので、どのクラスのオブジェクトがスレッドの間で共有されうるかを、コンパイル時におおよそ決められる。これを 2 つの目的に使う。

1 つ目は、計装を減らすことである。`Thread.new` のブロックがキャプチャする値、`Queue#push` の値、グローバル変数、クラス変数、定数から型をたどる。そこから到達しないクラスの ivar へのアクセスは計装しない。到達するかどうかを広めに見積もれば（判断できないときは到達するとみなせば）、見逃しは増えない。実行時の共有ビットは残す。

2 つ目は、ロックセットの lint（`spinel --race=lint`）である。Ruby の `synchronize` はブロックなので、どこでどのロックを持っているかを構文から決めやすい。スレッドの開始点（`Thread.new` のブロック）から呼ばれうるメソッドの中で、同じ ivar への 2 つのアクセスのうち少なくとも一方が書き込みで、共通のロックを持っていない組を候補にする。RacerD の考え方に近い。候補は警告にとどめ、`race` ポリシーで実際に起こせたものだけを競合として報告する。

### 5.8 統合と配布

`spin test --race` には、今の `--schedules=N` に加えて、`--jobs`、`--policy`、`--format=sarif` を持たせる（上流の `tools/spin.rb` の変更）。

GitHub Actions 向けには、Spinel と spinel-race を用意し、`spin test --race` を実行し、SARIF を `github/codeql-action/upload-sarif` でアップロードする composite action を作る。

配布の形は未決とする（D4）。候補は、spin のパッケージにする、Spinel のリリースに同梱する、spinel-race を単体でリリースする（ビルド済みのブリッジと CLI）、の 3 つである。

## 6. データ形式

### 6.1 replay v2

次は例である。

```
spinel-sched 2
program counter.rb sha256=9f2c41e0
spinel <spinel --version の出力>
policy pct:7:3:180
choices 8214
0*812 1 0*33 2 0*1024 1 0*6342
```

- 1 行目は形式とバージョンを表す。
- `program` から `choices` までは、CLI が書いて照合する情報である。ランタイムは読み飛ばす。
- 本体は、空白か改行で区切った要素の並びである。`D` は 62 進の 1 桁（`0-9a-zA-Z`）で 1 つの選択を表し、`D*N` は同じ選択の N 回の繰り返しを表す。
- 選択の数が `choices` と合わないとき、CLI は警告を出す。

### 6.2 トレース（E3）

ファイルの先頭にサイト表の指紋を置き、そのあとに 24 バイトの固定長のレコードを並べる。

| フィールド | 型 | 内容 |
|---|---|---|
| addr | u64 | アクセスの場所か、同期オブジェクト |
| site | u32 | サイト番号 |
| tid | u32 | 観測コアのスレッド番号 |
| kind | u8 | READ、WRITE、ACQ、REL、FORK、JOIN、PUSH、POP、SIGNAL、WAIT |
| pad | 7 バイト | 予備 |

圧縮は、大きさが問題になってから考える。

### 6.3 報告の JSON

§5.5.3 の形とする。`schema` が 1 の間は、項目を追加することはあっても、項目を消したり意味を変えたりはしない。

### 6.4 抑制ファイル

§5.5.6 の形とする。1 行に、種類、1 つか 2 つのサイト、理由を書く。理由のない行は読み込みのときに拒否する。

## 7. 性能

### 7.1 予算（案）

| 項目 | 今（出典） | 目標（案） |
|---|---|---|
| 1 回の実行の固定費 | 約 2 秒（README、macOS） | 0.2 秒以下 |
| 定常の遅さ（競合検出モード） | 約 10 倍（README）。25〜80 倍（フォーク版 docs/race.md） | 5 倍以下 |
| メモリ | 約 4 倍（README）。3〜4 倍（同） | 4 倍以下 |
| 定常の遅さ（スケジュール探索モード） | 測っていない | 2 倍以下 |

### 7.2 測り方

`tools/overhead.sh` を Linux でも動くようにする。`/usr/bin/time -v` を使うか、`getrusage` を呼ぶ小さな C のラッパーを使う。そのうえで、次の 4 つを分けて測る。

1. フックだけのコスト（何もしないフックで測る）
2. ブリッジの処理のコスト（TSan の呼び出しを空にして測る）
3. TSan の検査のコスト
4. 起動の時間（何もしないプログラムで測る）

起動の約 2 秒のように大きい項目は、Linux では perf、macOS では Instruments で関数ごとの内訳を取る。

### 7.3 コストを減らす候補

どれを選ぶかは、内訳が分かってから決める。

- 固定費: fork サーバー（§5.4.5）
- アクセスごとのコスト: 静的な脱出解析で計装を減らす（§5.7）。同じスレッドが同期を挟まずに同じ場所へ続けてアクセスするとき、2 回目以降の検査を省く。アクセスごとの `__tsan_ignore_thread_end`/`begin` の切り替えをやめられるかを調べる。ただし W2 の制約がある。
- 割り当てごとのコスト: `sp_hook_alloc` で TSan の状態を消すのを、以前に共有されたことのある領域だけにする。

## 8. テストと評価

| 層 | 内容 | 頻度 |
|---|---|---|
| 単体 | replay v2 の読み書き、ロック順序の閉路検出、PCT と POS の選択、指紋 | push ごと |
| サンプル | `test/race/*.rb` と `.race`。機能を追加するたびに、検出すべき例と検出してはいけない例を対で追加する | push ごと |
| T5 | Spinel のスレッドテスト（`test/race/existing.txt` の 539 件）で誤報が出ないこと | 週 1 回と、エンジンや計装を変えたとき |
| ベンチ | 既知のバグを集めたベンチマークで、ポリシーとエンジンごとの検出率と、最初に見つけるまでのスケジュール数 | 毎晩 |
| ミューテーション | 競合のないプログラムから `synchronize` を 1 つずつ外した変種を作り、検出できた割合を見る | 毎晩 |
| 環境 | macOS arm64、Linux x86-64、Linux aarch64。clang の複数のバージョン | push ごと。一部は毎晩 |

ベンチマークには、次の種類の問題を入れる。

- データ競合: ivar、Array、Hash、String、ブロックがキャプチャしたローカル変数、グローバル変数とクラス変数、Struct、レシーバが式の呼び出し、`||=` による遅延初期化、フラグを使った公開
- 原子性違反: 確かめてから実行する処理（check-then-act）、2 つに分けた `synchronize`
- デッドロック: ロックを取る順の逆転、ConditionVariable の誤った待ち方
- 誤報が出やすい例（競合はない）: join、Queue による受け渡し、Mutex、ConditionVariable、パイプ、trap、ファイナライザー、fork

既存のベンチマークにある問題を参考に、同じ型の問題を Ruby で書く。RFF は SCTBench と ConVul で評価し、Fray は SCTBench と JaConTeBe で評価している。

## 9. 互換性と移行

次のものは壊さない。

- `bin/spinel-race prog.rb [-o OUT]` と `bin/spinel-race --run prog.rb ARGS`
- `SPINEL_SCHED=random:SEED`、`replay:STRING`、`pct:SEED[:DEPTH[:STEPS]]`
- 報告の 1 行目が `spinel-race:` で始まること、アクセスの行の形、終了コード 66
- `SPINEL_RACE_TSAN_TEXT`、`SPINEL_ACC_ALL`、`TSAN_OPTIONS`

移行は次の順に進める。

1. ブリッジをファイルに分ける。動作は変えない。`src/race.c` は互換のために残し、新しいファイルを呼ぶだけにする。
2. 新しいフックは、バージョン番号と機能ビットで有無を確かめてから使う。古いランタイムでは、その機能を使わずに動く。
3. 新しいエンジンとポリシーはオプションとして入れ、§8 の評価で問題がなかったものから既定にする。

## 10. 決定事項と未決事項

### 10.1 決まっていること

| 決定 | 根拠 |
|---|---|
| TSan を使い、独自の検出器は作らない（R0） | docs/r0.md |
| ランタイムのロックを囲む仕組み（H2）は作らない | 同期を無視する方法で足りた（docs/r0.md） |
| 同じスレッドの Fiber は、TSan の上ではそのスレッドと同じものとして扱う | 並列に実行されない（docs/design.md） |

### 10.2 未決事項

| ID | 問い | 候補 | 決め方 |
|---|---|---|---|
| D1 | replay v2 をどこに入れるか | Spinel の記録を拡張する（提案）、ブリッジのポリシーの中で完結させる | 記録は Spinel の `sched_choose_ids` にあるので、Spinel 側を提案する。上流が受け入れないときはブリッジ側で作る |
| D2 | Ruby の Mutex をどう TSan に写すか | 今の HB 注釈と独自のロック表、TSan の mutex 注釈 API | R0 と同じく小さな実験で、報告の内容、デッドロック検出の質、誤報、コストを比べる |
| D3 | Queue の順序を要素ごとにするか | キュー単位（今）、要素ごと | オプションで入れ、T5 とベンチで誤報が出ないと確かめてから決める |
| D4 | 配布の形 | spin のパッケージ、Spinel に同梱、単体のリリース | 上流化が終わってから、上流と相談して決める |
| D5 | CLI と予測エンジンの言語 | Ruby（Spinel でコンパイル）、C | CLI は Ruby で始める。予測エンジンは、ベンチのトレースで速さを比べて決める |
| D6 | 予測の方式 | WCP、SyncP、両方 | ベンチで、見つけた競合の数と時間を比べる |
| D7 | ベンチマークの置き場所 | このリポジトリ、別のリポジトリ | 問題が 100 本を超えたら分ける |

## 11. リスク

| リスク | 影響 | 対策 |
|---|---|---|
| 上流の変更が多く、フックの rebase の手間が増える | すべての作業が止まる | 早く上流に入れる。パッチを小さくする。フックのテストを上流に置く |
| 使っている TSan の API が変わる | ブリッジが動かなくなる | `__tsan_on_report`、`__tsan_get_report_*`、fiber と java の API を `engine/tsan.c` に閉じ込め、clang の複数のバージョンで動かす CI で検出する |
| 新しい計装やエンジンが誤報を出す | 道具が信頼されなくなる | オプションから始め、T5 とベンチで誤報が出ないと確かめてから既定にする |
| トレースと予測のコストが大きい | 使われない | ポリシーのもとの小さなテストに限る。確認済みのものだけを失敗にする |
| 機能が増えて保守が追いつかない | 品質が落ちる | ベンチの数字で優先度を決め、フェーズごとに完了条件を置く（ROADMAP.md） |

## 参考文献

- ThreadSanitizer: [LLVM の TSan が、メモリ配置が合わないときに ASLR を切って再実行する変更（2024-01）](https://lists.llvm.org/pipermail/llvm-commits/Week-of-Mon-20240115/1281609.html)
- PCT: Burckhardt, Kothari, Musuvathi, Nagarakatte. A Randomized Scheduler with Probabilistic Guarantees of Finding Bugs. ASPLOS 2010.
- POS: Yuan, Yang, Gu. Partial Order Aware Concurrency Sampling. CAV 2018.
- SURW: Zhao, Wolff, Mathur, Roychoudhury. [Selectively Uniform Concurrency Testing](https://www.comp.nus.edu.sg/~umathur/publications/2025-asplos-zhao-surw-concurrency-testing/). ASPLOS 2025.
- RFF: Wolff, Shi, Duck, Mathur, Roychoudhury. [Greybox Fuzzing for Concurrency Testing](https://www.comp.nus.edu.sg/~umathur/publications/2024-asplos-wolff-rff-greybox-concurrency-fuzzing/). ASPLOS 2024.
- Fray: Li ほか. [Fray: An Efficient General-Purpose Concurrency Testing Platform for the JVM](https://arxiv.org/abs/2501.12618). OOPSLA 2025.
- RaceFuzzer: Sen. [Race Directed Random Testing of Concurrent Programs](https://www.cs.columbia.edu/~junfeng/10fa-e6998/papers/racefuzz.pdf). PLDI 2008.
- AtomFuzzer: Park, Sen. [Randomized Active Atomicity Violation Detection in Concurrent Programs](https://parlab.eecs.berkeley.edu/sites/all/parlab/files/Randomized%20Active%20Atomicity%20Violation%20Detection%20in%20Concurrent%20Programs.pdf). FSE 2008.
- DeadlockFuzzer: Joshi, Park, Sen, Naik. A Randomized Dynamic Program Analysis Technique for Detecting Real Deadlocks. PLDI 2009.
- Goodlock: Havelund. Using Runtime Analysis to Guide Model Checking of Java Programs. SPIN 2000.
- WCP: Kini, Mathur, Viswanathan. Dynamic Race Prediction in Linear Time. PLDI 2017.
- SyncP: Mathur, Pavlogiannis, Viswanathan. [Optimal Prediction of Synchronization-Preserving Races](https://www.comp.nus.edu.sg/~umathur/publications/2021-popl-mathur-syncp-race-prediction/). POPL 2021.
- Iterative context bounding: Musuvathi, Qadeer. Iterative Context Bounding for Systematic Testing of Multithreaded Programs. PLDI 2007.
- Trace simplification: Jalbert, Sen. A Trace Simplification Technique for Effective Debugging of Concurrent Programs. FSE 2010.
- RacerD: Blackshear, Gorogiannis, O'Hearn, Sergey. RacerD: Compositional Static Race Detection. OOPSLA 2018.
- Lu, Park, Seo, Zhou. Learning from Mistakes: A Comprehensive Study on Real World Concurrency Bug Characteristics. ASPLOS 2008.
- SARIF: [GitHub に SARIF ファイルをアップロードする](https://docs.github.com/en/code-security/how-tos/find-and-fix-code-vulnerabilities/integrate-with-existing-tools/upload-sarif-file)
