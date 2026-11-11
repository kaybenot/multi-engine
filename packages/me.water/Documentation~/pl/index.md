# Woda

Oceany, jeziora i rzeki, jak system wody w HDRP z Unity. [WaterSurface](api:WaterSurface) to dane jak wszystko inne: dodaj go do encji, a Universal Render Pipeline go narysuje; serwer dedykowany liczy **te same fale**, więc rzeczy pływają dokładnie tam, gdzie gracze widzą wodę.

| Typ | Gdzie | Uwagi |
|---|---|---|
| Ocean | wszędzie, na wysokości Transform | siatka podąża za kamerą aż po horyzont |
| Lake | w pudełku (`Size`: szerokość, głębokość, długość), obrócone przez yaw Transform | krótszy rozbieg wiatru: mniejsze fale przy tym samym wietrze; spokój przy brzegach |
| River | jak jezioro | `CurrentSpeed` (m/s) niesie wodę, jej fale i pływające ciała wzdłuż osi do przodu Transform (-Z) |

Encja → Water → Ocean / Lake / River tworzy wodę; jeziora i rzeki pokazują w widoku sceny swoje pudełko (a rzeka kierunek nurtu).

## Fale

Fale to symulacja FFT (Tessendorf) widma napędzanego wiatrem: `WindSpeed` i `WindDirection` je wybierają, `Amplitude` skaluje, `Choppiness` wyostrza grzbiety, `Seed` daje inny wzór. Trzy pasma po 64 × 64 fale coraz mniejszych rozmiarów obejmują od martwej fali po zmarszczki (przy wietrze 8 m/s znacząca wysokość fali to ~1,4 m, jak w widmie Piersona-Moskowitza).

Amplitudy pochodzą z ziarna (generator PCG - wszędzie te same liczby), fazy są liczone w podwójnej precyzji, a GPU (rysowanie) i CPU (`me::WaterSimulation`: zapytania, wyporność) rozwijają i przekształcają to samo widmo. Zegar jest serwera: u klientów fale są pokazywane w interpolowanym ticku renderowania, równo z encjami.

## Wygląd

| Pole | Co robi |
|---|---|
| Scattering Color | kolor głębokiej wody (światło rozproszone w niej) |
| Absorption Distance | na ile metrów widać w głąb: czyste morze ~20, jezioro ~5, mętna rzeka ~1 |
| Smoothness | jak bardzo powierzchnia jest lustrzana (odbicia nieba, z chmurami, i słońca) |
| Refraction | jak bardzo fale zginają to, co widać przez nie |
| Foam, Shore Foam | piana tam, gdzie fale się załamują (łamiące się grzbiety) i gdzie woda styka się z obiektami i brzegiem |
| Caustics | wzory światła na tym, co pod wodą (poziom jakości 2+) |

Render pipeline rysuje wodę po obiektach nieprzezroczystych i niebie (z refrakcją kopii koloru i głębi kamery), potem aerial perspective i mgłę. Z kamerą pod wodą powierzchnia jest widziana od spodu (całkowite wewnętrzne odbicie poza oknem Snella), a wszystko widać przez wodę. Poziom jakości *water*: 0 = dwa pasma, 1 = trzy, 2+ = gęstsza siatka oceanu i kaustyki.

## Kod gry

```csharp
// gdziekolwiek (serwer albo klient): woda w punkcie
if (Water.Sample(position, out var water) && water.Depth > 0)
    Log.Info($"{water.Depth:0.0} m pod wodą, nurt {water.Current}");

// serwer: skrzynia, która pływa (Collider + RigidBody + Buoyancy)
var crate = World.Create();
World.Add(crate, new Transform { Position = new Vector3(0, 2, 0) });
World.Add(crate, new Model());
World.Add(crate, Collider.Box(new Vector3(1, 1, 1)));
World.Add(crate, new RigidBody { Mass = 300f });
World.Add(crate, new Buoyancy { Volume = 1f, Height = 1f, Drag = 300f });
```

[Buoyancy](api:Buoyancy) podnosi ciało siłą ρ·g·`Volume` razy część `Height` pod wodą, z oporem względem nurtu, w każdym ticku serwera. Dla łodzi: kilka małych pływających ciał na statku albo próbkowanie wody w kilku punktach we własnym systemie (`Water.Sample` + `Physics.AddImpulse`).

Żeby zmienić morze wszystkim (sztorm), zmień `WindSpeed` / `Amplitude` powierzchni na serwerze: replikują się do każdego klienta.
