#include "scenery_renderer.hpp"
#include "lamps.hpp"
#include "xi.hpp"
#include "pipeline.hpp"
#include "rt_assets.hpp"
#include "zc_crew.hpp"
#include "thread_end.hpp"
#include "look_motion.hpp"
#include "look_settings.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <unordered_map>
#include <cfloat>
#include <cstddef>
#include <emmintrin.h>

namespace xi12::native {
using namespace DirectX;
using Microsoft::WRL::ComPtr;
namespace {
// Packed equations follow the original VS1.1/PS1.1 programs; fixed-function
// keeps its vertex clamp, MODULATE2X color and MODULATE4X alpha ordering.
constexpr char shader[] = R"(
struct PointLight { float4 position; float4 diffuse; float4 attenuation; float4 ambient; };
cbuffer Object : register(b0) {
 row_major float4x4 world_to_clip; row_major float4x4 normal_matrix;
 row_major float4x4 world_to_view;
 float4 direction; float4 diffuse; float4 ambient; float4 material;
 float4 direction2; float4 diffuse2; float4 fog_color; float4 fog_params;
 float4 shadow_flags; float4 half_pixel;
 PointLight points[4];
 float4 own;        // our own sun light: toward the celestial light (view space, unit); w the tangent frame's handedness
 float4 own_view;   // x: the "sun only" view (the term is our light alone); y: the rounded-rock mode, 1 flat, 0 round;
                    // z: the painted colours' shade taken out (0 none to 1 all); w: this draw adds our light (its own light is not the zone's)
 float4 own_color;  // for a draw that adds it: the zone's sun or moon colour (the game's, tinted); w (every draw):
                    // round rock's cut softened, 0 by the true face to 1 by the smooth normal
 float4 own_local;  // ... and the way toward it in the piece's own space (unit; the bump path's normals live there)
 float4 bounce;     // bounce light: x on; y the meters' light scaled; z the least light, as a share of the ambient; w: their light alone (a check)
 row_major float4x4 view_to_world;   // ... the main view's space to the world's (row vectors)
 float4 bounce_grid[5];              // ... each grid's first cell and its meter spacing (look_bounce_read.hlsli)
 float4 bounce_middle;               // ... the point the grids are centred on; w: cells up or down to each grid's middle
 float4 closed;     // closed-in places (with bounce light): x the open sky's edge (bounce_closed; 0: off), y how much of the
                    // game's light is kept there (the indoor dial), w: the check view's open sky edge (0: off)
 float4 least;      // bounce light: the least light anywhere, a colour (minimum brightness; 0 none), meters or not
 float4 steady;     // ... held steady where no sky is seen (look_steady): each colour's factor there; w the open sky's edge (0: off)
 float4 maps;       // material maps (material_maps.hpp): x their tilt's strength on this draw (0: none; below 0, the
                    // pack's normals alone, its pack.ini saying it has no roughness: the finish as without maps); y the check view:
                    // 1 maps, 2 missing from pack, 3 + class for labelled scenery (class 0 unassigned). z: its label's
                    // roughness byte plus 256 times its kind (0: no label); w: its finish grid's tile (minus: clamped).
 float4 water;      // the zone's water (water_map.hpp): x, y the world x and z of the map's first square's corner; z 1: the
                    // map is there on this draw; w 1: a solid piece's own colour carries its depth under the water
 float4 water_size; // ... x, y the map's squares each way; z 1: the game's own picture of the water's surface (a sea drawn
                    // as scenery), left to the game's light; 2: a picture named as the water's surface; 3: the zone's sea lies
                    // at 0 past its marked water too (water_past_marks); w 1: path tracing reads the relief (relief_marked)
 float4 water_sheets; // ... the sea the game draws past it (WaterSheets): x, y its first square's corner, z, w its squares each way (0: none)
 float4 layer;      // the frame's seed (x) for a ground layer's second draw; y, z (local zonecull wx56): kStripGlare and kStripPearl
};
Texture2D base_map : register(t0); Texture2D normal_map : register(t1);
float3 pearl(float3 c) {   // (glow_strips.hpp; `white` takes most of the khaki out that the zone's yellow-green light gives the calmed paint)
 const float l=dot(c,float3(.299,.587,.114)),k=smoothstep(.45,.7,l); const float3 white=float3(1.12,1.06,1.26);
 return layer.z>0 ? lerp(c,l,layer.z*k)*lerp(1,white,k) : c;
}
Texture2D mat_normal : register(t2); Texture2D mat_rm : register(t3);   // the material maps (empty views without)
SamplerState sampler0 : register(s0); SamplerState sampler1 : register(s1);
)" R"(
// Bounce light: the helper's light meters, and how they are read (the same
// text the helper reads them with).
Texture2D<float4> bounce_light : register(t36); Texture2D<float2> bounce_reach : register(t37);
SamplerState bounce_linear : register(s5);
// The zone's water (water.z): from above, its level over each unit square of the world (1e30: none; +y is down). What
// lies under the level is under water: it keeps the colours the game paints there (the game's own water: the darkness
// on Windurst's pond beds), and path tracing's water mirror lies over it. y: a higher water over the square (WaterMap::
// upper: its level and the height down to which a point belongs to it, 64ths of a unit, low and high; 0 none). On a
// square with no water, y is the shore instead (WaterMap::shore, shore_far): the nearest water's level in 64ths of a unit,
// low, and how many squares away, high (0: none near).
Texture2D<uint2> water_map : register(t38);
bool water_past_marks() { return water.z>0 && water_size.z>2.5; }   // (Arrapago Reef: its open sea is a painted bed a unit under 0, unmarked)
float water_level(float3 at) {
 const float2 cell=floor(at.xz-water.xy);
 const float unmarked=water_past_marks() ? 0 : 1e30;
 if(water.z<=0 || any(cell<0) || any(cell>=water_size.xy)) return unmarked;
 const uint2 w=water_map.Load(int3(cell,0));
 if(!(asfloat(w.x)<1e29)) return unmarked;
 return w.y && at.y<float(asint(w.y)>>16)/64 ? float(asint(w.y<<16)>>16)/64 : asfloat(w.x);
}
// How much of the painted shade Original Surface Shading leaves by the water (1 all of it): under the water's level and up to .3
// over it all (the shore's corners are painted with the bed's), none from a unit over it; and by distance, all within 8
// squares of the water, none from 16 (WaterMap::kShore). Smooth both ways: a rule that stopped where the water's squares
// stopped was a straight line on Valkurm's beach.
float water_keep(float3 at) {
 if(water_past_marks()) return saturate((1+at.y)/.7);   // (its sandbars and rocks far out as its shores)
 const float2 cell=floor(at.xz-water.xy);
 if(water.z<=0 || any(cell<0) || any(cell>=water_size.xy)) return 0;
 const uint2 w=water_map.Load(int3(cell,0));
 const bool water=asfloat(w.x)<1e29;
 if(!water && !w.y) return 0;
 const float level=water ? water_level(at) : float(asint(w.y<<16)>>16)/64, far=water ? 0 : float(w.y>>16);
 return saturate((1-(level-at.y))/.7)*saturate((16-far)/8);   // (+y is down: level-at.y is the height over the water)
}
// How far in from the water's edge, smoothed (WaterMap::inside, kInside squares at most, in its 255ths): 0 on the edge,
// 1 a square and a half in and beyond.
Texture2D<float> water_inside : register(t40);
float water_in(float3 at) {
 const float v=water_inside.SampleLevel(bounce_linear,(at.xz-water.xy)/water_size.xy,0)*255;
 return saturate((v-.5)/1.5);
}
float water_deep(float3 view_at) {   // how far under the water's level a point lies (0: not under it)
 const float3 at=mul(float4(view_at,1),view_to_world).xyz;
 const float deep=max(at.y-water_level(at),0);
 // Shallow water comes in from nothing at the marking's edge (the mirror by the depth, look_bounce.hlsl); water deep at
 // its edge (a canal's wall, a dock) stays as deep, its mirror whole up to the wall.
 [branch] if(deep>0 && deep<.8) return deep*lerp(water_in(at),1,smoothstep(.4,.8,deep));
 return deep;
}
// The sea the game draws past the water it marks (water_sheets, WaterSheets: the height of its sheet over each 4 units'
// square, 1e30 none, and how much of it shows there): how much of a sheet shows over the four squares round a point (by
// nearness to their middles), and how far over the highest of those sheets the point lies (+y is down; under it: below 0). A point under such a sheet, or
// within 2 hundredths over it (Kazham's mud lies 0.02 under its sea's sheet), where over half of one shows, is
// the sea's.
Texture2D<float2> sea_sheets : register(t39);
float sea_sheet_near(float3 view_at, out float over) {
 const float3 at=mul(float4(view_at,1),view_to_world).xyz;
 over=1e30;
 if(water_sheets.z<=0) return 0;
 const float2 c=(at.xz-water_sheets.xy)/4-.5, c0=floor(c), f=c-c0;
 float share=0,level=1e30;
 [unroll] for(int i=0;i<4;++i) {
  const int2 cell=int2(c0)+int2(i&1,i>>1);
  if(any(cell<0) || any(cell>=int2(water_sheets.zw))) continue;
  const float2 l=sea_sheets.Load(int3(cell,0));
  if(l.x>1e29) continue;
  share+=(i&1 ? f.x : 1-f.x)*(i>>1 ? f.y : 1-f.y)*l.y; level=min(level,l.x);
 }
 over=level-at.y;
 return share;
}
)"
#include "look_bounce_read.inc"
R"(
struct Input { float3 p:POSITION; float3 n:NORMAL; float4 color:COLOR; float2 uv:TEXCOORD0; float3 t:TANGENT; };
struct Vertex { float4 p:SV_Position; float4 color:COLOR; float2 uv:TEXCOORD0; float3 tangent_light:TEXCOORD1;
 float3 direct:TEXCOORD2; float3 indirect:TEXCOORD3; float fog:TEXCOORD4;
 float3 add:TEXCOORD15;   // a draw that adds our sun or moon (own_view.w): its smooth share of it, else 0
 float3 view_at:BOUNCE0; float3 view_n:BOUNCE1;   // the point and the piece's own normal in the view's space (bounce light)
 float clip_w:BOUNCE2;   // the clip w (a cut-out's own card, ps_sun_cut)
 float3 kept:BOUNCE3;    // closed-in places: the game's light, its ambient and the zone's light at the dial (closed.y);
                         // plain: all of it (as `direct`), bump: what `indirect` holds
};
Vertex vs_main(Input v) {
 Vertex o; o.p=mul(float4(v.p,1),world_to_clip); o.color=v.color.bgra; o.uv=v.uv;
 float fd=material.x>.5 ? o.p.w : abs(mul(float4(v.p,1),world_to_view).z);
 // The game's fog, from fog_params.x to .y; .z: 0 no fog, else where it is whole. Beyond .y (Draw Distance): the
 // game's own ramp to 80 % fog, then on from there to whole fog at .z, so far land shows through it and fades at the edge.
 float fog=saturate((fog_params.y-fd)/(fog_params.y-fog_params.x));
 if(fog_params.z>fog_params.y && fog<.2) { float knee=fog_params.y-.2*(fog_params.y-fog_params.x); fog=.2*saturate((fog_params.z-fd)/(fog_params.z-knee)); }
 o.fog=fog_params.z>0 ? fog : 1;
 float3 local=0;
 float3 point_position=material.x>.5 ? v.p : mul(float4(v.p,1),world_to_view).xyz;
 float3 point_normal=material.x>.5 ? v.n : mul(float4(v.n,0),normal_matrix).xyz;
 if(material.x<.5 && fog_params.w>.5 && dot(point_normal,point_normal)>0) point_normal=normalize(point_normal);
 for(uint i=0;i<(uint)material.w;++i) {
  if(material.x<.5 && points[i].position.w<0) {
   local+=points[i].diffuse.rgb*max(dot(point_normal,-points[i].position.xyz),0)+points[i].ambient.rgb;
   continue;
  }
  float3 delta=points[i].position.xyz-point_position; float d2=dot(delta,delta);
  if(d2>0 && d2<=points[i].position.w) {
   float inv=rsqrt(d2), ndl=max(dot(delta,point_normal)*inv,0);
   float3 contribution;
   if(material.x>.5) contribution=points[i].diffuse.rgb*points[i].diffuse.w*ndl/d2;
   else {
    float den=dot(points[i].attenuation.xyz,float3(1,sqrt(d2),d2)); float att=den>0 ? rcp(den) : 1;
    contribution=(points[i].diffuse.rgb*ndl+points[i].ambient.rgb)*att;
   }
   local+=contribution;
  }
 }
 if(material.x>.5) {
  // The original does not normalize these vectors. COLOR1 clamps at the VS output.
  float3 tl=float3(dot(v.t,direction.xyz),dot(cross(v.n,v.t),direction.xyz),dot(v.n,direction.xyz));
  o.tangent_light=saturate(tl*.5+.5);
  o.direct=diffuse.rgb*o.color.rgb; o.indirect=(ambient.rgb+local)*o.color.rgb;
  o.kept=(ambient.rgb*closed.y+local)*o.color.rgb;
 } else {
  float3 n=point_normal;
  float3 d=diffuse.rgb*max(dot(n,-direction.xyz),0);
  float3 d2=diffuse2.rgb*max(dot(n,-direction2.xyz),0);
  o.direct=saturate((ambient.rgb+d+d2+local)*o.color.rgb);
  o.indirect=saturate((ambient.rgb+d*(1-shadow_flags.z)+d2*(1-shadow_flags.w)+local)*o.color.rgb);
  o.kept=saturate((ambient.rgb*closed.y+d*lerp(1,closed.y,shadow_flags.z)+d2*lerp(1,closed.y,shadow_flags.w)+local)*o.color.rgb);
  o.tangent_light=0;
 }
 // A piece whose own light is not the zone's (a covered area's) keeps that light and adds our sun or moon: its smooth
 // share, from the piece's own normals as the game would light it.
 o.add=0;
 if(own_view.w>.5) o.add=own_color.rgb*max(material.x>.5 ? dot(v.n,own_local.xyz) : dot(point_normal,own.xyz),0)*o.color.rgb;
 o.view_at=mul(float4(v.p,1),world_to_view).xyz; o.view_n=mul(float4(v.n,0),world_to_view).xyz;
 o.clip_w=o.p.w;
 o.p.xy+=half_pixel.xy*o.p.w;
 return o;
}
// The pixel's colour with the celestial light's visibility given; `shadowed`: the same with that light taken away
// entirely (the ray-traced sun's term is the difference; ps_main never uses it, and the compiler drops it there).
// `added`: our sun or moon on a draw that adds it (own_view.w), in the colour only; such a draw's own light is not the
// celestial one, so the bump path's stays in `shadowed` too (the plain path's already does: its z and w are 0).
// Bounce light: where the helper's light meters know this pixel's place, their light takes the place of the game's flat
// ambient, and is never less than the share of that ambient kept as the least light (`swap`, added wherever the ambient
// was), nor than the least light anywhere (`least`: minimum brightness, of the zone's ambient, where the meters are or
// not). Asked for with the piece's own smooth normal, bent by its relief where given (`lit_n`; its true face where that
// normal looks away from it), from a point lifted off the true face.
// Closed-in places (closed.x): where the meters around a piece see no
// open sky (a lift car under the Metalworks' roof, the Eldieme Necropolis, Fei'Yin) it keeps the game's light as the
// game gives it: nothing traced (no sun or moon of ours added either), no meters' light in the ambient's place, its
// ambient and the zone's light at the indoor dial (closed.y). Our lamps come on top. Between open and closed the two
// blend, the traced light's share (the term) with them.
// `cutout`: the program may draw a cut-out (material.y); ps_sun_own never does, and without the test that could discard
// its pixels the card can test depth before shading.
// `own_bump`: a bump piece's normal in the game's tangent frame from the material maps (w 1; ps_sun_own), in place of the
// game's own bump map (w 0). `lit_n`: the normal the meters are asked with, bent by the piece's relief (ps_sun_own's
// rn; 0: the smooth one). `met_light`: the meters' light as read here (0: not read), for relief_marked.
// (local zonecull) `sun_less`: what the least light raised this pixel by over the share of it the sun adds to (least.w), taken
// off the sun's or moon's share: sunlit ground is as the default minimum brightness has it, shade keeps the raised light.
static float3 sun_less=0;
float4 shade(Vertex v,float visibility,out float3 shadowed,float3 added,bool cutout,float4 own_bump,float3 lit_n,out float3 met_light) {
 // A surface with no texture shows its painted colour, as Direct3D passes the colour on through a stage with none bound
 // (device.cpp's rule): half white against the doubling below (2*texel.rgb); its alpha stays whole, as before.
 float4 texel=(material.x<.5 && material.z<.5) ? float4(.5,.5,.5,1) : base_map.Sample(sampler0,v.uv);
 if(layer.z>0) texel.rgb=pearl(texel.rgb);
 float3 face=cross(ddy(v.view_at),ddx(v.view_at)),swap=0,alone=0;   // (the slopes outside the branch)
 float inside=0,no_sky=0;
 met_light=0;
 [branch] if(bounce.x>.5) {
  face=dot(face,face)>0 ? normalize(face) : -normalize(v.view_at);
  if(dot(face,v.view_at)>0) face=-face;
  float3 n=dot(lit_n,lit_n)>0 ? lit_n : dot(v.view_n,v.view_n)>0 ? normalize(v.view_n) : face;
  if(dot(n,face)<0) n=face;
  float sky;
  const float4 met=bounce_read(mul(float4(v.view_at,1),view_to_world).xyz,normalize(mul(float4(n,0),view_to_world).xyz),
                               normalize(mul(float4(face,0),view_to_world).xyz),sky);
  met_light=met.rgb;
  alone=met.rgb*bounce.y;
  const float3 held=steady.w>0 ? lerp(1,steady.rgb,bounce_closed(met,sky,steady.w)) : 1;   // (closed in: the day's light, not the hour's)
  swap=(max(alone,held*max(met.a*bounce.z*ambient.rgb,least.rgb))-met.a*ambient.rgb)*v.color.rgb;
  sun_less=(max(alone,held*max(met.a*bounce.z*ambient.rgb,least.rgb))-max(alone,held*max(met.a*bounce.z*ambient.rgb,least.rgb*least.w)))*v.color.rgb;
  if(closed.x>0) inside=bounce_closed(met,sky,closed.x);
  if(closed.w>0) no_sky=bounce_closed(met,sky,closed.w);
 }
 float3 rgb,rgb0=2*texel.rgb*(material.x>.5 ? v.indirect+swap : saturate(v.indirect+swap)),kept;
 if(material.x>.5) {
  float3 n=normal_map.Sample(sampler1,v.uv).xyz*2-1;
  if(own_bump.w>.5) n=own_bump.xyz;
  const float3 lit=v.direct*saturate(dot(n,v.tangent_light*2-1));
  rgb=2*texel.rgb*((own_view.w>.5 ? lit*visibility+max(added-sun_less,0) : max(lit*visibility+added-sun_less,0))+v.indirect+swap);
  if(own_view.w>.5) rgb0=2*texel.rgb*(lit+v.indirect+swap);
  kept=2*texel.rgb*(lit*lerp(1,closed.y,shadow_flags.z)+v.kept);
 } else {
  rgb=2*texel.rgb*saturate(v.indirect+(own_view.w>.5 ? (v.direct-v.indirect)*visibility+max(added-sun_less,0) : max((v.direct-v.indirect)*visibility+added-sun_less,0))+swap);
  kept=2*texel.rgb*saturate(v.kept);
 }
 [branch] if(inside>0) { rgb=lerp(rgb,kept,inside); rgb0=lerp(rgb0,kept,inside); }
 float4 color=saturate(float4(rgb,4*texel.a*v.color.a));
 if(cutout && material.y>.5) clip(floor(color.a*255+.5)-96.5);
 color.rgb=lerp(fog_color.rgb,color.rgb,saturate(v.fog));
 shadowed=lerp(fog_color.rgb,saturate(rgb0),saturate(v.fog));
 if(bounce.w>.5) color.rgb=shadowed=saturate(alone);   // the check view: the meters' light alone, as on a white surface
 // The check view of where no sky is seen: violet by how closed in, at the closed-in rule's edge or the fill's.
 if(closed.w>0) color.rgb=shadowed=lerp(color.rgb,float3(.75,.2,.9),.7*no_sky);
 return color;
}
float4 ps_main(Vertex v):SV_Target {
 float3 shadowed,met;
 return shade(v,1,shadowed,0,true,0,0,met);
}
)" R"(
// The ray-traced sun: today's colour in full light, and beside it the
// celestial light's share of it (where this surface receives that light: shadow_flags.y) and this surface's depth as
// the depth buffer gets it (its depth bias in half_pixel.z), so the helper can tell it is still the surface shown. A
// ground layer (a blended scenery surface: the game's layer, drawn without depth writes and with its layer bias, on its
// own scenery) blends its share over the share below by its alpha, as it blends its colour, and the
// helper traces the ground under it; a transport's blended layers keep only the share below. Negated on a cut-out
// while trees and fences cast (half_pixel.w): the helper traces those pixels from their own point.
struct SunOut { float4 color:SV_Target0; float4 term:SV_Target1; float depth:SV_Target2; };
SunOut ps_sun(Vertex v) {
 SunOut o; float3 shadowed,met;
 o.color=shade(v,1,shadowed,v.add,true,0,0,met);   // a cut-out that adds our light: its smooth share (v.add), traced from its point
 o.term=float4(shadow_flags.y>.5 || own_view.w>.5 ? max(o.color.rgb-shadowed,0) : 0,o.color.a);
 o.depth=v.p.z+half_pixel.z;
 if(half_pixel.w>.5) o.depth=-o.depth;
 return o;
}
#ifdef XI12_OWN
// Our own sun and moon light, for our scenery that is not a cut-out: the
// celestial light's share of each pixel comes from the surface's true face, so a face turned from the light gets none and
// the helper's ray, from the exact point, decides the rest. Ambient, the zone's other light, lamps and fog stay the game's.
// Beside it the depth (the depth buffer's own value: SV_Position.z already carries the draw's bias, pipeline.cpp) and the
// surface the helper starts its ray from (the exact clip w; the true face normal).
struct OwnVertex { Vertex v; float4 at:TEXCOORD12; float3 tangent:TEXCOORD13; float3 sun:TEXCOORD14; };
OwnVertex vs_own(Input i) {
 // The painted colours' dial (own_view.z: how much of their shade is taken out, 0 none to 1 all): a colour painted
 // darker than the game's neutral grey is brightened toward it, its hue kept; a brighter one (a glowing piece) is left
 // as it is. (The stream's order is blue, green, red: vs_main turns it.) look_bounce.hlsl's rays do the same.
 // Under the zone's water the painted shade stays whole, whatever the dial: there it is the game's painted water (at
 // none of it Windurst's ponds were bare beds), and by the shore, fading with height and distance (water_keep).
 float lift=own_view.z;
 [branch] if(water.z>0) lift*=1-water_keep(mul(float4(mul(float4(i.p,1),world_to_view).xyz,1),view_to_world).xyz);
 if(lift>0) { const float l=2*dot(i.color.xyz,float3(.114,.587,.299)); if(l<1) i.color.xyz*=1+lift*(1/max(l,.05)-1); }
 if(layer.y>0) { const float l=2*dot(i.color.xyz,float3(.114,.587,.299)); if(l>1) i.color.xyz*=lerp(1,1/l,layer.y); }
 OwnVertex o; o.v=vs_main(i);
 o.at=float4(mul(float4(i.p,1),world_to_view).xyz,o.v.p.w);   // the view-space point; the clip w
 o.tangent=mul(i.t,(float3x3)world_to_view);
 // The plain path's own celestial light before its clamp (vs_main's d and d2 where they are the zone's light), for the
 // sun-only view.
 float3 n=mul(float4(i.n,0),normal_matrix).xyz;
 if(fog_params.w>.5 && dot(n,n)>0) n=normalize(n);
 o.sun=material.x>.5 ? 0 : (diffuse.rgb*max(dot(n,-direction.xyz),0)*shadow_flags.z+diffuse2.rgb*max(dot(n,-direction2.xyz),0)*shadow_flags.w)*o.v.color.rgb;
 // A bump piece that adds our light: the way toward it in the game's own tangent frame (as vs_main's tangent_light).
 if(material.x>.5 && own_view.w>.5)
  o.sun=saturate(float3(dot(i.t,own_local.xyz),dot(cross(i.n,i.t),own_local.xyz),dot(i.n,own_local.xyz))*.5+.5);
 return o;
}
)" XI12_HLSL_OCT16 R"(// Material maps (material_maps.hpp): `base` tilted by the map (`tilt`: its x and y, DirectX's way, green toward +v) on a
// frame made from the screen slopes of the point (dp1, dp2) and of its uv (du1, du2): the game's meshes carry no tangents
// (Vana Client's zone.wgsl surface()). The frame's sign from the slopes' own turn against `base`, so it holds whichever
// way a face is wound or turned. No tilt: `base`.
float3 bend(float3 base,float2 tilt,float3 dp1,float3 dp2,float2 du1,float2 du2) {
 const float3 p2=cross(dp2,base),p1=cross(base,dp1);
 const float s=dot(cross(dp1,dp2),base)<0 ? -1 : 1;
 const float3 t=(p2*du1.x+p1*du2.x)*s,b=(p2*du1.y+p1*du2.y)*s;
 const float len=max(dot(t,t),dot(b,b));
 if(!(len>1e-20)) return base;
 const float k=rsqrt(len);
 return normalize(t*k*tilt.x+b*k*tilt.y+base*sqrt(max(1-dot(tilt,tilt),0)));
}
// A lamp's glass (closed.z's 4: SceneRegistry::lamp_glass) in the normal's second lowest bit: the helper's lamps light it
// evenly, whichever way it faces.
// Path tracing's fog: which of the frame's fog colours this piece is fogged toward (closed.z: 0 none of them, 1 to 3),
// in the lowest bit of each half of the lamp surface's normal (a 65 535th of its range: every reader may ignore it).
uint fog_marked(uint n) { const uint i=uint(closed.z+.5); return (n&0xFFFEFFFCu)|(i&1)|((i&4)>>1)|((i&2)<<15); }
// Path tracing (water_size.w): the relief's share of the light from all round, the meters' light at the bent normal
// over theirs at the smooth one (0.5 to 2), in the normal's bits 2 to 5 and 17 to 20 (a 4 096th of its range), as
// 128 + 127 log2 of it (128 where nothing bends the normal or no meters are read). Path tracing hands it to the grain
// remover with the surface's colour, so the bump map's shading is kept as the texture is: traced, it came only as
// grain, which the grain remover smoothed away (Fei'Yin's rock). View space in; `face` the true face. `lit`: the meters'
// light at the bent normal, which shade() has read already (the same point, face and normal: not read again).
uint relief_marked(uint n,float3 at,float3 sn,float3 rn,float3 face,float3 lit) {
 if(water_size.w<.5) return n;
 uint q=128;
 [branch] if(bounce.x>.5 && any(rn!=sn)) {
  const float3 p=mul(float4(at,1),view_to_world).xyz,f=normalize(mul(float4(face,0),view_to_world).xyz);
  const float3 w=float3(.2126,.7152,.0722);
  const float s=dot(bounce_read(p,normalize(mul(float4(sn,0),view_to_world).xyz),f).rgb,w);
  const float r=dot(lit,w);
  if(s>1e-4 && r>1e-4) q=uint(clamp(round(128+127*log2(r/s)),1,255));
 }
 return (n&0xFFE1FFC3u)|((q&15)<<2)|((q>>4)<<17);
}
)" R"(
struct OwnOut { float4 color:SV_Target0; float4 term:SV_Target1; float depth:SV_Target2; uint2 surface:SV_Target3; uint2 lamps:SV_Target4; float4 paint:SV_Target5; };
OwnOut ps_sun_own(OwnVertex o) {
 // The material maps' slopes and texels before any branch (they take derivatives): the map's tilt at the draw's
 // strength, less its average tilt (its last level: ground tiles laid at different turns lit each tile apart, Vana's
 // checkerboard), and never past 72 degrees. Empty views (no maps) give none. A bump piece (material.x) takes them at
 // 100 % at least: below that its own bump map fades into them (below).
 const float3 dp1=ddx(o.at.xyz),dp2=ddy(o.at.xyz); const float2 du1=ddx(o.v.uv),du2=ddy(o.v.uv);
 float2 tilt=(mat_normal.Sample(sampler0,o.v.uv).rg-mat_normal.SampleLevel(sampler0,o.v.uv,16).rg)*2*(material.x>.5 ? max(abs(maps.x),1) : abs(maps.x));
 if(dot(tilt,tilt)>.9025) tilt*=.95*rsqrt(dot(tilt,tilt));
 float map_rough=0;
 [branch] if(maps.x>0) map_rough=mat_rm.SampleGrad(sampler0,o.v.uv,du1,du2).r;
 uint2 cell=0;
 [branch] if(maps.w!=0) {
  // The base texture wraps, except for clamped scenery. The matching cell's kind stays hard (the check view); its
  // roughness blends between the four nearest cells' centres (hard, each cell showed as a square of shine on the ground).
  const float2 uv=maps.w<0 ? saturate(o.v.uv) : frac(o.v.uv);
  const int t=int(abs(maps.w))-1, left=(t>>9)*32, top=(t&511)*32;   // (material_maps.cpp: columns of 512 grids)
  const int2 at=min(int2(uv*32),31);
  cell.y=uint(mat_rm.Load(int3(at.x+left,at.y+top,0)).a*255+.5);
  const float2 f=uv*32-.5,w=f-floor(f);
  int2 lo=int2(floor(f)),hi=lo+1;
  if(maps.w<0) { lo=clamp(lo,0,31); hi=clamp(hi,0,31); } else { lo&=31; hi&=31; }
  // (an unassigned cell takes the texture's label, or none's 1 without one: matte, fading softly into its neighbours)
  const float4 rs=float4(mat_rm.Load(int3(lo.x+left,lo.y+top,0)).r,mat_rm.Load(int3(hi.x+left,lo.y+top,0)).r,
                         mat_rm.Load(int3(lo.x+left,hi.y+top,0)).r,mat_rm.Load(int3(hi.x+left,hi.y+top,0)).r);
  const float label=float(uint(maps.z)&255)/255;
  const float4 q=rs>0 ? rs : (label>0 ? label : 1);
  const float r=lerp(lerp(q.x,q.y,w.x),lerp(q.z,q.w,w.x),w.y);
  cell.x=max(uint(r*255+.5),1u);
 }
 // The triangle's own plane (every lane of the quad lies on it), turned to the side the camera sees.
 float3 n=cross(dp2,dp1);
 n=dot(n,n)>0 ? normalize(n) : -normalize(o.at.xyz);
 if(dot(n,o.at.xyz)>0) n=-n;
 Vertex v=o.v; const bool bump=material.x>.5;
 // The zone's water over this pixel: how deep under it this point lies (0: dry).
 float deep=0;
 bool sea=false;   // under the game's own sea beyond the water it marks: its surface whole, the game's picture of it under the mirror, at any depth (a bed a hair under the level came in only partly, a straight line at the marked water's edge; the deeper bed by the pier showed its own colour, and the step between them was a line across the sea: Kazham)
 // The marked water by the sea takes the depth that gives the sea's whole mirror (look_bounce.hlsl: all of it from 0.4
 // deep) as it nears the sea, over half a square from its squares and a fifth of a unit of height over its sheet: where
 // Valkurm's beach slopes under its sea's sheet, and where the sheet's squares end by the mangroves, the beach's shallow
 // water (a sixth of the mirror) met the sea's (all of it) in a line.
 [branch] if(water.z>0) {
  deep=water_deep(v.view_at);
  float over; const float share=sea_sheet_near(v.view_at,over);
  // (over a bed well under it the sheet is the sea wherever it lies, seen or not (WaterSheet::kLies): Ceizak's round ones
  // are thin where they meet over its bay, Bibiki's is all but gone over its west shore's painted bed)
  sea=share>lerp(.5,.02,smoothstep(.8,1.6,-over)) && over<.02;
  // The sea's level is its sheet's: a point far under it is that deep. Taken as 0 deep, its mirror lay at the point
  // itself, so a gully under the sheet's box below the sea's level (Qufim's) mirrored up to the eye's height, a line.
  if(sea) deep=max(deep,-over);
  else if(deep>0) deep=max(deep,.4*saturate(2*share)*(1-smoothstep(.02,.22,over)));
  // So too where no water is marked and the sheet fades out over a bed that rises to it (Ceizak's beach).
  else if(share>0 && over<0) deep=.4*saturate(2*share)*(1-smoothstep(.8,1.6,-over));
 }
 // It receives the light where the game's own light here is the zone's (plain: either directional light; bump: its one).
 const bool receives=shadow_flags.y>.5 && (shadow_flags.z>.5 || (!bump && shadow_flags.w>.5));
 const float3 cs=diffuse.rgb*shadow_flags.z+diffuse2.rgb*shadow_flags.w;   // the game's celestial colour (tinted)
 const float ndl=dot(n,own.xyz);
 float3 m=bump ? normal_map.Sample(sampler1,v.uv).xyz*2-1 : float3(0,0,1);
 // The facing the cut is made by: the true face's, or by the dial (own_color.w) the piece's own smooth normal's (the
 // true face's where that one shows its other side, as the lamp surface's below). The true face is one value over a triangle, so
 // its cut is a step along the triangle's edge; the smooth normal changes across a triangle and is shared at its edges,
 // so its cut is a fade that runs across them.
 float3 sn=dot(v.view_n,v.view_n)>0 ? normalize(v.view_n) : n;
 if(dot(sn,n)<0) sn=n;
 // The dial softens the cut of the pieces that receive the zone's light (rock in the open). A covered or indoor piece's
 // added light keeps the true face's cut: softened, a wall turned from the moon near a corner (its smooth normals lean
 // around it) took a share whose ray, from the wall's far side at a grazing angle, changed its answer every frame
 // (the Metalworks' grain).
 const float cut=lerp(ndl,dot(sn,own.xyz),receives ? own_color.w : 0);
 // The material maps' relief in our sun or moon: flat, the true face bent by the map lit as the true face is; round, the
 // game's rounded light by how much more or less the bent smooth normal faces the light (0 to twice). `rn` also goes to
 // the lamp surface, so path tracing's lamps, bounces, mirrors and grain remover take the relief. None: as before.
 const bool mapped=maps.x!=0;
 const float3 fn=mapped ? bend(n,tilt,dp1,dp2,du1,du2) : n;
 float3 rn=mapped ? bend(sn,tilt,dp1,dp2,du1,du2) : sn;
 // A bump piece: the game's own bump map bends the smooth normal on the game's tangent frame, so our light (the meters,
 // lamps, bounces and grain remover) keeps the relief the game's own light, which ours replaces, drew. With our maps
 // below 100 % it fades into theirs (`fade`, their share): Material Maps 1 % shows the game's relief as 0 % does, where
 // the maps alone at 1 % were all but flat (a stone floor became a mirror); from 100 % theirs alone, as before.
 float3 game_rn=sn;
 if(bump) {
  float3 t=o.tangent-sn*dot(sn,o.tangent);
  t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(sn,abs(sn.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
  const float3 g=m.x*t+m.y*own.w*cross(sn,t)+m.z*sn;
  if(dot(g,g)>1e-12) game_rn=normalize(g);
 }
 if(bump && !mapped) rn=game_rn;
 const float fade=min(abs(maps.x),1);
 const float fndl=dot(fn,own.xyz),relief=mapped && !bump ? min(saturate(dot(rn,own.xyz))/max(dot(sn,own.xyz),.05),2) : 1;
 // A bump piece (the game's kind 3: much of the zones' ground and walls) with our maps takes them in place of the game's
 // own bump map from 100 % (as Vana Client does; below, faded in over it), as a normal in the game's tangent frame: on
 // the true face in the flat mode (as the frame below), on the smooth normal in the round one (as its vertex light was
 // made).
 if(bump && mapped) {
  const bool flat=own_view.y>.5; const float3 base=flat ? n : sn,bent=flat ? fn : rn;
  float3 t=o.tangent-base*dot(base,o.tangent);
  t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(base,abs(base.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
  const float3 theirs=float3(dot(bent,t),dot(bent,own.w*cross(base,t)),dot(bent,base));
  m=fade<1 ? lerp(m,theirs,fade) : theirs;   // (from 100 %: theirs exactly, as before)
  if(fade<1) rn=normalize(lerp(game_rn,rn,fade));
 }
 // Remix's soften (rtx.shadowTerminator.soften, after Chiang, Li and Burley 2019) on that facing: none from behind
 // it, whole within 2.9 to 8.6 degrees of it, the wider the more the normal map tilts.
 const float soft=smoothstep(0,lerp(.14944,.04998,saturate(m.z*rsqrt(max(dot(m,m),1e-8)))),cut);
 float visibility=1;
 if(receives) {
  if(own_view.y>.5) {   // flat: the brightness of the true face
   if(bump) {   // the normal map on a frame stood on the true face (the game's tangent, its handedness)
    float3 t=o.tangent-n*dot(n,o.tangent);
    t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(n,abs(n.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
    v.tangent_light=saturate(float3(dot(t,own.xyz),dot(own.w*cross(n,t),own.xyz),ndl)*.5+.5);
    v.direct=cs*v.color.rgb; visibility=soft;
   } else v.direct=saturate(v.indirect+v.color.rgb*cs*max(fndl,0));
  } else visibility=soft*relief;   // round: the game's own sun light, gone where the true face turns from it
 }
 // A piece whose own light is not the zone's (a covered area's): that light stays as the game gives it, and our sun or
 // moon comes on top, shaped as a receiving piece's is (round: the piece's own smooth share, gone where the true face
 // turns away; flat: the true face's). The ray then keeps or removes it.
 const bool adds=!receives && own_view.w>.5;
 float3 added=0;
 if(adds) {
  if(bump) {
   float3 tl=o.sun;
   if(own_view.y>.5) {
    float3 t=o.tangent-n*dot(n,o.tangent);
    t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(n,abs(n.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
    tl=saturate(float3(dot(t,own.xyz),dot(own.w*cross(n,t),own.xyz),ndl)*.5+.5);
   }
   added=v.color.rgb*own_color.rgb*saturate(dot(m,tl*2-1))*soft;
  } else added=own_view.y>.5 ? v.color.rgb*own_color.rgb*max(fndl,0) : v.add*soft*relief;
 }
 OwnOut r; float3 shadowed,met_rn; r.color=shade(v,visibility,shadowed,added,false,float4(m,bump && mapped ? 1 : 0),rn,met_rn);   // (never a cut-out: state() picks it for alpha_mode != 1 only)
 r.term=float4(receives || adds ? max(r.color.rgb-shadowed,0) : 0,r.color.a);
 [branch] if(own_view.x>.5) {   // sun only: our light alone (no ambient, other light or lamps), fogged toward black
  float4 texel=(!bump && material.z<.5) ? float4(.5,.5,.5,1) : base_map.Sample(sampler0,v.uv);
  if(layer.z>0) texel.rgb=pearl(texel.rgb);
  const float3 alone=adds ? saturate(added) : !receives ? 0 : bump ? v.direct*saturate(dot(m,v.tangent_light*2-1))*visibility :
                     own_view.y>.5 ? saturate(v.color.rgb*cs*max(fndl,0)) : saturate(o.sun)*soft*relief;
  r.term.rgb=saturate(v.fog)*saturate(2*texel.rgb*max(alone-sun_less,0));
 }
 r.depth=o.v.p.z;
 // ... and its finish for path tracing's shine, in the lowest 4 bits of each half of the true face (a 2 048th of its
 // range: every reader may ignore it; look_bounce.hlsl's truth_pixel reads it). Its low 6 bits: the roughness of the
 // material maps, the finish grid or the label (1 to 63 in 63rds; 0: none, the dial's); its top 2: the material's kind
 // as the shine takes it (0 not known, 1 known, 2 metal), the grid's cell's or else the label's. A texture with a grid is
 // known throughout: its unassigned cells are matte by their roughness, which fades softly into their neighbours.
 const uint rough=maps.x>0 ? clamp(uint(map_rough*255+.5),1u,255u) : cell.x ? cell.x : uint(maps.z)&255;
 const uint kind=cell.y ? cell.y : uint(maps.z)>>8;
 const uint finish=(rough ? max((rough*63+127)/255,1u) : 0u)|(kind==3 ? 128u : kind!=0 || maps.w!=0 ? 64u : 0u);
 r.surface=uint2(asuint(o.at.w),(oct16(n)&0xFFF0FFF0u)|(finish&15)|((finish>>4)<<16));
 // Lamps and torches as our own lights (written only where the lamp surface is a target): what the helper lights this
 // pixel by: the surface's own colour (its texture times its painted colour, half of what a light of 1 shows), the
 // fog's share, and the piece's smooth normal turned to the side the camera sees (sn), bent by the material maps or the
// game's own bump map (rn).
 float3 own_colour=((!bump && material.z<.5) ? float3(.5,.5,.5) : pearl(base_map.Sample(sampler0,v.uv).rgb))*v.color.rgb;
 // The material maps' check: green where this texture has maps, red where the pack has none for it, over the picture and
 // over the own colour path tracing lights.
 if(maps.y>=3) {
  // Unassigned, stone, wood, metal, sand, soil, snow, fabric, paper, vegetation, ice, ceramic and water imagery.
  static const float3 classes[13]={float3(.22,.22,.22),float3(.52,.60,.72),float3(.66,.32,.12),
    float3(.12,.78,.93),float3(.93,.73,.25),float3(.46,.22,.12),float3(.8,.94,1),
    float3(.70,.26,.75),float3(.91,.78,.62),float3(.25,.70,.18),
    float3(.42,.84,1),float3(.81,.38,.20),float3(.12,.33,.85)};
  const float3 tint=classes[cell.y ? cell.y : uint(maps.y)-3];
  r.color.rgb=tint; own_colour=tint*.5;
 } else if(maps.y>.5) {
  const float3 tint=maps.y<1.5 ? float3(.1,.85,.1) : float3(.9,.1,.1);
  r.color.rgb=lerp(r.color.rgb,tint,.55); own_colour=lerp(own_colour,tint*.5,.6);
 }
 // The game's own picture of the water's surface, where it is not under the water (a ship's sea, at the level): no
 // colour of its own, so path tracing leaves it to the game's light, as it leaves the sea the game draws beyond it as
 // an effect (lit by ours, the piece was a paler rectangle in that sea, round the ship).
 // A picture the game names as the water's surface (water_size.z 2: Mount Zhayolm's river, at the level and so 0 deep):
 // the water's surface itself, map or none: the mirror lies on it whole.
 if(water_size.z>1.5 && water_size.z<2.5) deep=-2;
 else if(water_size.z>.5 && water_size.z<1.5 && deep<.05) { own_colour=0; deep=-1; }
 const uint3 q=uint3(saturate(own_colour)*255+.5);
 r.lamps=uint2(q.x|(q.y<<8)|(q.z<<16)|(uint(saturate(v.fog)*255+.5)<<24),relief_marked(fog_marked(oct16(rn)),v.view_at,sn,rn,n,met_rn));
 // (where it is a target: a ground layer blends it by its alpha, and leaves the alpha under it. A solid piece's alpha
 // (water.w) says how deep under the zone's water it lies, 0 for dry, as the root of its 64th, 253 255ths at most:
 // path tracing's water mirror goes by it, look_bounce.hlsl; 2 255ths at least where it rounds to any. 1: the game's own
 // picture of the sea, above: no mirror on it, nor on the wake the game lays over it. 1 255th: a picture of the water's
 // surface. Under the game's own sea beyond the water it marks (`sea`), the depth's lowest bit is set, 3 255ths at least
 // (the game's picture of it under its mirror). (Sand lying at the level itself, Buburimu's beach, is dry: rounding its depth of a few
 // millionths of a unit up flipped it wet and dry from frame to frame.)
 const float code=sqrt(saturate(deep/64));
 const uint depth_q=sea && deep>=0 ? (uint(clamp(code*255+.5,2,253))&~1u)|1u : code*255>=.5 ? uint(clamp(code*255+.5,2,253))&~1u : 0;   // (elsewhere even)
 // (That rounds by half a unit 15 down, so the level came out in steps and what it mirrored had stairs for edges. The rest
 // of the root, in 16ths of a 255th, is in the lowest 6 bits of the exact distance, its 100 000th: look_bounce.hlsl.)
 if(water.w>.5 && depth_q) r.surface.x=(r.surface.x&~63u)|(uint(clamp(code*255,1,254)*16)&63u);
 r.paint=float4(saturate(own_colour),water.w>.5 ? (deep<-1.5 ? 1./255 : deep<0 ? 1 : depth_q/255.) : r.color.a);
 if(water.w>.5) r.color.a=0;   // (none of the game's water over it yet: its sheets add how much of each shows, DrawKey::own_alpha)
 return r;
}
)" R"(
// Only the ground layer's second draw can discard. Keep the solid shader free to test depth early.
// Returning just the surface lets the compiler drop lighting and water work that cannot affect it.
uint2 ps_layer(OwnVertex o) : SV_Target3 {
 const OwnOut r=ps_sun_own(o);
 uint h=(uint(o.v.p.x)*1973u)^(uint(o.v.p.y)*9277u)^(uint(layer.x)*26699u);
 h=(h^61u)^(h>>16); h*=9u; h^=h>>4; h*=0x27d4eb2du; h^=h>>15;
 if(r.color.a<=(h&0xFFFFu)/65536.) discard;
 return r.surface;
}
// A cut-out (a tree, a fence) under our own light: ps_sun, and beside it its own card as our scenery writes its surface
// (the exact clip w; the card's plane, turned to the side the camera sees): its depth is marked, so the helper traces it
// from its own point, and with the card it starts that ray from the exact point, off the card on the light's side (a
// ray that started on the card and ran along it met its own card: whole leaf cards going dark and coming back as a bush
// swayed under a high moon). And while lamps and torches are our own lights, the lamp surface: its own colour, the fog's
// share, and its smooth normal as the game lights by it (whichever side it shows).
)" R"(
struct CutOut { float4 color:SV_Target0; float4 term:SV_Target1; float depth:SV_Target2; uint2 surface:SV_Target3; uint2 lamps:SV_Target4; };
CutOut ps_sun_cut(Vertex v) {
 const SunOut s=ps_sun(v);
 CutOut o; o.color=s.color; o.term=s.term; o.depth=s.depth;
 float3 card=cross(ddy(v.view_at),ddx(v.view_at));
 card=dot(card,card)>0 ? normalize(card) : -normalize(v.view_at);
 if(dot(card,v.view_at)>0) card=-card;
 o.surface=uint2(asuint(v.clip_w),oct16(card));
 const float3 own_colour=((material.x<.5 && material.z<.5) ? float3(.5,.5,.5) : pearl(base_map.Sample(sampler0,v.uv).rgb))*v.color.rgb;
 const uint3 q=uint3(saturate(own_colour)*255+.5);
 const float3 n=dot(v.view_n,v.view_n)>0 ? normalize(v.view_n) : float3(0,0,-1);
 // Metal here (a grate, an iron fence, an ornament: its label's kind, or its finish grid's cell where the picture has
 // one with metal in it, maps.w; material_maps.cpp's kinds, metal 3) in the normal's bit 2: path tracing mirrors it as
 // metal (look_bounce.hlsl's truth_pixel). Every other cut-out stays matte: leaves, grass and bark.
 uint kind=uint(maps.z)>>8;
 [branch] if(maps.w>0) {
  const int t=int(maps.w)-1;
  const int2 at=min(int2(frac(v.uv)*32),31);
  const uint cell=uint(mat_rm.Load(int3(at.x+(t>>9)*32,at.y+(t&511)*32,0)).a*255+.5);
  if(cell) kind=cell;
 }
 // (the normal's bits 4 to 7 and 20 to 23 left clear: path tracing reads a target's flash there on every marked pixel,
 // look_bounce.hlsl; a cut-out's own bits read as a flash of up to 8 lit whole trees and grass)
 o.lamps=uint2(q.x|(q.y<<8)|(q.z<<16)|(uint(saturate(v.fog)*255+.5)<<24),fog_marked(oct16(n)&0xFF0FFF0Bu)|(kind==3 ? 4u : 0u));
 return o;
}
#endif
)";
struct Constants {
 XMFLOAT4X4 clip, normal, view;
 XMFLOAT4 direction,diffuse,ambient,material,direction2,diffuse2,fog_color,fog_params,shadow_flags,half_pixel;
 struct Point { XMFLOAT4 position,diffuse,attenuation,ambient; } points[4];
 XMFLOAT4 own,own_view,own_color,own_local;   // our own sun light only (zero otherwise)
 XMFLOAT4 bounce; XMFLOAT4X4 view_to_world; XMFLOAT4 bounce_grid[5]; XMFLOAT4 bounce_middle;   // bounce light only (zero otherwise)
 XMFLOAT4 closed;   // ... and closed-in places
 XMFLOAT4 least;    // ... and the least light anywhere
 XMFLOAT4 steady;   // ... held steady in closed-in places
 XMFLOAT4 maps;     // the material maps' strength on this draw (0: none; below 0: their normals alone)
 XMFLOAT4 water,water_size,water_sheets;   // our own water on this draw (zero otherwise)
 XMFLOAT4 layer;              // a ground layer's surface draw (zero otherwise)
};
static_assert(offsetof(Constants,bounce)%16==0 && sizeof(Constants)%16==0,"the shader's Object block");
XMFLOAT4 unpack_color(DWORD value) { return {float((value>>16)&255)/255,float((value>>8)&255)/255,float(value&255)/255,float(value>>24)/255}; }
// (local zonecull p2) A draw's constants into the upload ring with streaming stores (the same bytes; no read of the
// ring's lines first). The caller fences once after its last.
inline void zc_stream_copy(void *dst,const void *src,size_t bytes) {
    auto *d=static_cast<__m128i *>(dst); auto *s=static_cast<const __m128i *>(src);
    for(size_t i=0;i<bytes/16;++i) _mm_stream_si128(d+i,_mm_loadu_si128(s+i));
}

}
bool SceneryRenderer::pipeline() {
    if (root_) return true;
    if (pipeline_attempted_) return false;
    pipeline_attempted_ = true;
    // (the base map, the game's bump map, and the material maps' two)
    D3D12_DESCRIPTOR_RANGE textures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,4,0,0,0}, sampler{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,2,0,0,0};
    D3D12_DESCRIPTOR_RANGE bounce_pictures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,5,36,0,0};   // bounce light: the meters' light and reach; the water's maps
    D3D12_ROOT_PARAMETER parameters[4]{};
    parameters[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[1].ParameterType=parameters[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable={1,&textures}; parameters[2].DescriptorTable={1,&sampler};
    D3D12_STATIC_SAMPLER_DESC fixed{};
    fixed.Filter=D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;   // s5: linear, clamped (the meters' pictures)
    fixed.AddressU=fixed.AddressV=fixed.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP; fixed.MaxAnisotropy=1;
    fixed.ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER; fixed.MaxLOD=FLT_MAX; fixed.ShaderRegister=5;
    bounce_parameter_=3u;   // after the others
    parameters[bounce_parameter_].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; parameters[bounce_parameter_].DescriptorTable={1,&bounce_pictures};
    D3D12_ROOT_SIGNATURE_DESC desc{bounce_parameter_+1,parameters,1,&fixed,D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    std::string program=shader;
#ifdef XI12_SCENE_DEBUG
    if(cfg_int("native.m1_scenery_test_tint",0)) program.replace(program.find("return color;"),13,"return float4(1,0,1,color.a);");
#endif
    // Through the shader cache: compiled on the render thread they held a zone's first frame for half a second, every session.
    const auto compile=[&](const std::string &text,const char *entry,const char *target,ComPtr<ID3DBlob> &out) {
        out=r_->shaders->compile(text,entry,target,nullptr,D3DCOMPILE_OPTIMIZATION_LEVEL3); return out!=nullptr;   // (failures logged there)
    };
    ComPtr<ID3DBlob> blob,error;
    if (FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
        !compile(program,"vs_main","vs_5_0",vs_) || !compile(program,"ps_main","ps_5_0",ps_) || !compile(program,"ps_sun","ps_5_0",sun_ps_)) {
        log("native: scenery color shader failed: %s",error?static_cast<const char *>(error->GetBufferPointer()):"a shader (the line before)"); return false;
    }
    // Our own sun light's shaders, from the same text with its block in. Without it our own light is unavailable and the sun
    // keeps today's path; the rest is unaffected.
    const std::string own="#define XI12_OWN 1\n"+program;
    if(!compile(own,"vs_own","vs_5_0",own_vs_) || !compile(own,"ps_sun_own","ps_5_0",own_ps_) ||
       !compile(own,"ps_layer","ps_5_0",layer_ps_)) {
        log("native: scenery: our own sun light's shaders failed, so it is unavailable");
        own_vs_.Reset(); own_ps_.Reset();
    }
    // A cut-out's lamp surface (lamps and torches as our own lights on trees and fences): without it they keep the game's.
    else if(!compile(own,"ps_sun_cut","ps_5_0",cut_ps_)) {
        log("native: scenery: the cut-outs' lamp surface shader failed, so trees, fences and characters keep the game's lamp light");
        cut_ps_.Reset();
    }
    return SUCCEEDED(r_->dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root_)));
}
ID3D12PipelineState *SceneryRenderer::state(DXGI_FORMAT color,DXGI_FORMAT depth,const ScenerySurface &surface,bool reverse_cull,unsigned bias,bool rigid,bool ours,bool layer,PsoMemo *memo) {
    const unsigned cull=surface.two_sided ? D3D12_CULL_MODE_NONE : reverse_cull ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK;
    const bool sun=sun_;   // the ray-traced sun's two targets beside the colour
    const bool own=sun && sun_own_;   // our own sun light: its surface as a fourth target, for every draw of the pass
    ours=ours && own;                 // this draw lit by our own light (not a cut-out)
    const bool lamps=own && sun_lamps_;   // lamps and torches as our own lights: the lamp surface as a fifth target
    const bool paint=lamps && sun_paint_;  // ... and the layered own colour as a sixth
    const bool wire=wireframe_;   // Ashita's /fillmode
    layer=layer && ours && surface.blend && !rigid;   // a ground layer's surface draw: the surface target alone
    const uint64_t key=unsigned(color)|(uint64_t(unsigned(depth))<<16)|(uint64_t(cull)<<32)|(uint64_t(surface.blend)<<36)|(uint64_t(bias)<<40)|(uint64_t(rigid)<<49)|(uint64_t(sun)<<50)|(uint64_t(own)<<51)|(uint64_t(ours)<<52)|(uint64_t(lamps)<<53)|(uint64_t(paint)<<54)|(uint64_t(wire)<<55)|(uint64_t(layer)<<56);
    const unsigned memo_at=unsigned((key>>32)^(key>>37)^(key>>43)^(key>>52))&31;
    if(memo && memo->key[memo_at]==key) return memo->pso[memo_at];
    {
        std::shared_lock<std::shared_mutex> lock(pipelines_lock_);
        auto found=pipelines_.find(key);
        if(found!=pipelines_.end()) { if(memo) { memo->key[memo_at]=key; memo->pso[memo_at]=found->second.Get(); } return found->second.Get(); }
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature=root_.Get(); p.VS={vs_->GetBufferPointer(),vs_->GetBufferSize()}; p.PS={ps_->GetBufferPointer(),ps_->GetBufferSize()};
    // Stream 1 is the whole vertex (upload); these offsets and look_motion.cpp's COLOR/TEXCOORD follow SceneryVertex.
    static_assert(offsetof(SceneryVertex,normal)==12 && offsetof(SceneryVertex,color)==24 && offsetof(SceneryVertex,uv)==28 && offsetof(SceneryVertex,tangent)==36);
    const D3D12_INPUT_ELEMENT_DESC input[]{
        {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,1,12,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R8G8B8A8_UNORM,1,24,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,1,28,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"TANGENT",0,DXGI_FORMAT_R32G32B32_FLOAT,1,36,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}};
    p.InputLayout={input,5u}; p.SampleMask=UINT_MAX; p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.RasterizerState.FillMode=wire?D3D12_FILL_MODE_WIREFRAME:D3D12_FILL_MODE_SOLID; p.RasterizerState.CullMode=D3D12_CULL_MODE(cull); p.RasterizerState.DepthClipEnable=TRUE;
    p.RasterizerState.DepthBias=-int(bias);
    auto &blend=p.BlendState.RenderTarget[0]; blend.RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
    blend.BlendEnable=surface.blend; blend.SrcBlend=D3D12_BLEND_SRC_ALPHA; blend.DestBlend=D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp=blend.BlendOpAlpha=D3D12_BLEND_OP_ADD; blend.SrcBlendAlpha=D3D12_BLEND_ZERO; blend.DestBlendAlpha=D3D12_BLEND_ONE;   // (the solid piece's alpha stays: DrawKey::own_alpha)
    p.DepthStencilState.DepthEnable=TRUE; p.DepthStencilState.DepthWriteMask=surface.blend && !rigid?D3D12_DEPTH_WRITE_MASK_ZERO:D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_LESS_EQUAL;
    p.NumRenderTargets=1; p.RTVFormats[0]=color; p.DSVFormat=depth; p.SampleDesc.Count=1;
    if(sun) {   // the sun term and our depth: surfaces that write depth write both; a blended one blends its term in and leaves the depth alone
        p.PS={sun_ps_->GetBufferPointer(),sun_ps_->GetBufferSize()};
        p.NumRenderTargets=3; p.RTVFormats[1]=DXGI_FORMAT_R8G8B8A8_UNORM; p.RTVFormats[2]=DXGI_FORMAT_R32_FLOAT;
        p.BlendState.IndependentBlendEnable=TRUE;
        for(unsigned i=1;i<3;++i) p.BlendState.RenderTarget[i].RenderTargetWriteMask=surface.blend && i==2?0:D3D12_COLOR_WRITE_ENABLE_ALL;
        if(surface.blend) {   // a ground layer's share over the share below, as its colour (a transport's layers: the share below only)
            auto &t=p.BlendState.RenderTarget[1]; t.BlendEnable=TRUE;
            t.SrcBlend=t.SrcBlendAlpha=rigid?D3D12_BLEND_ZERO:D3D12_BLEND_SRC_ALPHA; t.DestBlend=t.DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA;
            t.BlendOp=t.BlendOpAlpha=D3D12_BLEND_OP_ADD;
        }
        if(own) {   // the surface beside our depth: written with it by our own light's draws and by a cut-out (its own card), never blended
            p.NumRenderTargets=4; p.RTVFormats[3]=DXGI_FORMAT_R32G32_UINT;
            if(ours) {
                const auto &ps=layer ? layer_ps_ : own_ps_;
                p.VS={own_vs_->GetBufferPointer(),own_vs_->GetBufferSize()}; p.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
            }
            const bool cut=!ours && !surface.blend && cut_ps_;
            if(cut) p.PS={cut_ps_->GetBufferPointer(),cut_ps_->GetBufferSize()};
            p.BlendState.RenderTarget[3].RenderTargetWriteMask=(ours || cut) && !surface.blend ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
            if(lamps) {   // the lamp surface: written with the surface, by the same draws
                p.NumRenderTargets=5; p.RTVFormats[4]=DXGI_FORMAT_R32G32_UINT;
                p.BlendState.RenderTarget[4].RenderTargetWriteMask=(ours || cut) && !surface.blend ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
                if(paint) {   // the own colour: a solid piece of ours writes it, its ground layer blends over it as its colour (not a
                              // transport's: they keep the share below); cut-outs are marked and read the lamp surface
                    p.NumRenderTargets=6; p.RTVFormats[5]=DXGI_FORMAT_R8G8B8A8_UNORM;
                    auto &t=p.BlendState.RenderTarget[5];
                    t.RenderTargetWriteMask=ours && !(surface.blend && rigid) ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
                    t.BlendEnable=surface.blend; t.SrcBlend=D3D12_BLEND_SRC_ALPHA; t.DestBlend=D3D12_BLEND_INV_SRC_ALPHA;
                    t.SrcBlendAlpha=D3D12_BLEND_ZERO; t.DestBlendAlpha=D3D12_BLEND_ONE;   // (its alpha stays the solid piece's under it: our water's depth)
                    t.BlendOp=t.BlendOpAlpha=D3D12_BLEND_OP_ADD;
                }
            }
        }
    }
    if(layer) {   // a ground layer's surface draw: its face and finish alone (the solid piece's depth kept), never blended (the
                  // shader leaves the pixels it does not cover)
        p.BlendState.IndependentBlendEnable=TRUE;
        for(unsigned i=0;i<p.NumRenderTargets;++i) { p.BlendState.RenderTarget[i].BlendEnable=FALSE; p.BlendState.RenderTarget[i].RenderTargetWriteMask=i==3 ? D3D12_COLOR_WRITE_ENABLE_GREEN : 0; }
    }
    ComPtr<ID3D12PipelineState> result;
    // A failure is kept as well, and said once: every draw with this key would ask for it again, every frame.
    if(const HRESULT built=r_->dev->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&result));FAILED(built))
        log("native: scenery: a pipeline could not be built (error 0x%08x, key 0x%llx): the draws that need it are left out, and it is not tried again",
            unsigned(built),static_cast<unsigned long long>(key));
    std::unique_lock<std::shared_mutex> lock(pipelines_lock_);   // (made by the other part meanwhile: that one stays)
    return pipelines_.emplace(key,std::move(result)).first->second.Get();
}
const SceneryRenderer::AssetBuffers *SceneryRenderer::upload(const std::shared_ptr<SceneryAsset> &asset) {
    if(const auto found=assets_.find(asset.get());found!=assets_.end()) {
        if(!found->second.owner.expired()) return &found->second;
        // An expired entry the colour pass's retirement sweep has not met yet: a
        // refreshed asset can reuse the address of an expired cache key.
        r_->buffer_free(found->second.memory);
        assets_.erase(found);
    }
    // One range for the whole model, each surface starting on 16 bytes: creating it is bookkeeping in the renderer's
    // buffer memory, and the data is copied through the upload ring before this submission's draws.
    const auto surface_bytes=[](const ScenerySurface &s) {
        return uint64_t(s.vertices.size())*(sizeof(SceneryVertex)+12*s.poses.size())+uint64_t(s.indices.size())*4;
    };
    uint64_t total=0;
    for(const auto &s:asset->surfaces) total=((total+15)&~uint64_t(15))+surface_bytes(s);
    AssetBuffers cache; cache.owner=asset;
    for(const auto &s:asset->surfaces)
        if(s.water) log("native: scenery: the water's surface: model '%s', %u corners",asset->name,unsigned(s.vertices.size()));
        else if(s.sea) log("native: scenery: the water's surface with a picture of its own (the game's light where it is not under water): model '%s', %u corners",asset->name,unsigned(s.vertices.size()));
        else if(s.water_picture) log("native: scenery: a picture of the water's surface (the mirror whole on it): model '%s', %u corners",asset->name,unsigned(s.vertices.size()));
        else if(s.water_sheet) log("native: scenery: the water's surface as a picture (out of the rays): model '%s', %u corners",asset->name,unsigned(s.vertices.size()));
    uint8_t *data=nullptr;
    if(total) {
        cache.memory=r_->buffer_alloc(total);
        if(!cache.memory.res) return nullptr;
        data=r_->buffer_fill(cache.memory,0,total);
        if(!data) {r_->buffer_free(cache.memory);return nullptr;}
    }
    uint64_t at=0;
    for (const auto &s:asset->surfaces) {
        at=(at+15)&~uint64_t(15);
        const auto vb=UINT(s.vertices.size()*sizeof(SceneryVertex)), pose_bytes=UINT(s.vertices.size()*12), ib=UINT(s.indices.size()*4);
        const uint64_t index_offset=uint64_t(vb)+uint64_t(pose_bytes)*s.poses.size();
        auto *cursor=data+at; memcpy(cursor,s.vertices.data(),vb); cursor+=vb;
        for(const auto &pose:s.poses) { memcpy(cursor,pose.data(),pose_bytes); cursor+=pose_bytes; }
        memcpy(cursor,s.indices.data(),ib);
        SurfaceBuffer b;
        // The attributes read the whole vertex (their offsets skip the position): AMD bounds a stream in whole strides, so a
        // view starting inside the vertex lost each surface's last one (dark, smeared triangles; issue 6).
        const auto gpu=cache.memory.gpu+at; b.attributes={gpu,vb,sizeof(SceneryVertex)};
        if(s.poses.empty()) b.positions.push_back({gpu,vb,sizeof(SceneryVertex)});
        else for(unsigned pose=0;pose<s.poses.size();++pose) b.positions.push_back({gpu+vb+uint64_t(pose)*pose_bytes,pose_bytes,12});
        b.indices={gpu+index_offset,ib,DXGI_FORMAT_R32_UINT}; b.count=UINT(s.indices.size()); cache.surfaces.push_back(std::move(b));
        at+=surface_bytes(s);
    }
    // A zone's models arrive as one burst through the upload ring. Passes set their state before their per-draw
    // uploads, and a full ring submits (ending the list under that state): keep room for the rest of the frame. Here,
    // before any pass state, a submission is safe.
    r_->reserve_upload(32ull<<20);
    return &assets_.emplace(asset.get(),std::move(cache)).first->second;
}
// A map of the zone's as a texture, 32 bits a texel or two (`fill` writes each row): made anew when its generation
// changes. False: none, or it could not be made. With no memory for it now it is tried again some seconds later, not at
// every draw (each try asks for the whole picture); a map larger than the upload ring never fits and is not tried again.
bool SceneryRenderer::map_upload(MapTexture &t,uint64_t generation,int width,int height,DXGI_FORMAT format,const std::function<void(uint32_t *row,UINT y)> &fill) {
    if(t.generation==generation && (t.srv!=UINT_MAX || r_->frame<t.retry)) return t.srv!=UINT_MAX;
    map_release(t); t.generation=generation; t.retry=UINT64_MAX;
    if(width<=0 || height<=0) return false;
    D3D12_HEAP_PROPERTIES heap{}; heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{}; desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width=UINT64(width); desc.Height=UINT(height);
    desc.DepthOrArraySize=1; desc.MipLevels=1; desc.Format=format; desc.SampleDesc.Count=1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{}; UINT rows=0; UINT64 row_bytes=0,total=0;
    r_->dev->GetCopyableFootprints(&desc,0,1,0,&foot,&rows,&row_bytes,&total);
    if(total>r_->upload_most()) { log("native: water: a map of %dx%d is larger than the upload ring: this zone goes without it",width,height); return false; }
    t.retry=r_->frame+600;
    if(FAILED(r_->dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&t.res)))) return false;
    const UploadAlloc up=r_->upload(total,D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    const UINT srv=up.cpu ? r_->srv_cpu.alloc() : UINT_MAX;
    if(srv==UINT_MAX) { r_->release_later(t.res.Detach()); return false; }
    r_->ensure_open();   // (a large piece from a full ring ended the list: the copy goes in a new one)
    for(UINT y=0;y<rows;++y) fill(reinterpret_cast<uint32_t *>(up.cpu+foot.Offset+UINT64(foot.Footprint.RowPitch)*y),y);
    D3D12_TEXTURE_COPY_LOCATION to{},from{};
    to.pResource=t.res.Get(); to.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.pResource=up.res; from.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; from.PlacedFootprint=foot; from.PlacedFootprint.Offset+=up.offset;
    r_->list->CopyTextureRegion(&to,0,0,0,&from,nullptr);
    D3D12_RESOURCE_STATES state=D3D12_RESOURCE_STATE_COPY_DEST;
    r_->transition(t.res.Get(),state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    D3D12_SHADER_RESOURCE_VIEW_DESC view{}; view.Format=format; view.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; view.Texture2D.MipLevels=1;
    r_->dev->CreateShaderResourceView(t.res.Get(),&view,r_->srv_cpu.at(srv));
    t.srv=srv;
    return true;
}
Image *SceneryRenderer::material_grids() {
    if(!material_labels_) return nullptr;
    if(!material_grids_.res || material_grids_.any_dirty) prepare_material_grids(material_grids_,device_);
    return material_grids_.srv!=UINT_MAX && !material_grids_.any_dirty ? &material_grids_ : nullptr;
}
void SceneryRenderer::map_release(MapTexture &t) {
    if(t.srv!=UINT_MAX) r_->srv_cpu.release(t.srv);
    if(t.res) r_->release_later(t.res.Detach());
    t.srv=UINT_MAX; t.generation=UINT64_MAX;
}
// A piece of the water's surface as it is placed (turned any way about the upright, never tilted): its height and the
// box on the ground round it, joined to a piece already noted at that height that it touches. A box may reach past the
// water's edge; that only matters where ground lies under the water's level without being under water.
void SceneryRenderer::note_water(const XMFLOAT4X4 &m,const ScenerySurface &s) {
    if(fabsf(m._12)>1e-3f || fabsf(m._32)>1e-3f || fabsf(m._21)>1e-3f || fabsf(m._23)>1e-3f) return;
    Water w; w.height=s.height*m._22+m._42;
    w.box[0]=w.box[1]=FLT_MAX; w.box[2]=w.box[3]=-FLT_MAX;
    for(unsigned i=0;i<4;++i) {
        const float x=s.box[i&1 ? 2 : 0],z=s.box[i&2 ? 3 : 1],wx=x*m._11+z*m._31+m._41,wz=x*m._13+z*m._33+m._43;
        w.box[0]=(std::min)(w.box[0],wx); w.box[1]=(std::min)(w.box[1],wz); w.box[2]=(std::max)(w.box[2],wx); w.box[3]=(std::max)(w.box[3],wz);
    }
    for(size_t i=0;i<water_.size();) {
        const Water &o=water_[i];
        if(fabsf(o.height-w.height)>0.05f || w.box[0]>o.box[2]+1.f || w.box[2]<o.box[0]-1.f || w.box[1]>o.box[3]+1.f || w.box[3]<o.box[1]-1.f) { ++i; continue; }
        w.box[0]=(std::min)(o.box[0],w.box[0]); w.box[1]=(std::min)(o.box[1],w.box[1]); w.box[2]=(std::max)(o.box[2],w.box[2]); w.box[3]=(std::max)(o.box[3],w.box[3]);
        water_.erase(water_.begin()+i);
        i=0;   // (the larger box may now touch another)
    }
    water_.push_back(w);
}
const std::vector<SceneryRenderer::Draw> &SceneryRenderer::select(const SceneRegistry &scene,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,unsigned view_id,bool &complete) {
    auto &opaque=draws_,&blend=blend_; opaque.clear(); blend.clear();
    if(view_id<2) water_.clear();   // (the flat view's or, in the headset, the left eye's: flat scenery is not drawn there)
    if(scene.view_requested && !scene.view_ready) {complete=false;return opaque;}
    // The list Device found for this view (SceneRegistry::picture_list), so where the eye's spot has none the picture keeps
    // to the game's own list, as the game's draws and the rays do. The inspection camera is not the game's: its spot alone.
    const auto view_list=independent_view_?(scene.view_requested?scene_view_query(scene.view_grid,eye).list:0):scene.picture_list(eye,view_id);
#ifdef XI12_SCENE_DEBUG
    auto &sample=views_[view_id]; sample={}; sample.frame=r_->frame; sample.epoch=scene.epoch; sample.eye=eye; sample.clip=vp;
#endif
    // A view the game's own rules decide (main view, eyes) records its camera, so a piece in a cell wholly outside
    // the view is known to be decided without being visited (SceneRegistry::selected_for_view).
    if(view_id<3 && scene.view_requested) {scene.view_clip[view_id]=vp;scene.view_clip_ready[view_id]=true;}
    const auto visit=[&](const SceneObject &o) {
#ifdef XI12_SCENE_DEBUG
        if ((inspection_filter_==1 && o.status==SceneStatus::Current) ||
            (inspection_filter_==2 && o.family!=SceneFamily::Scenery && o.family!=SceneFamily::Fixed && o.family!=SceneFamily::Transport) ||
            (inspection_filter_==3 && o.family!=SceneFamily::Wind) ||
            (inspection_filter_==4 && o.family!=SceneFamily::Actor)) return;
#endif
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,1);
#endif
        if(!((view_id==1 || view_id==2 || independent_view_)?covers_eye(scene,o):covers(scene,o))) return;
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,2);
#endif
        if(!scene.view_admits(o,view_list,eye)) return;
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,3);
#endif
        const auto lod=scene.lod(o,eye); if(lod>=3) return;
        const auto &asset=o.lods[lod]; if(!asset || !asset->covered || asset->empty) return;
        // The water's surfaces in reach, in view or not (a pixel under water may be in view when its piece's corners are not).
        if(view_id<2) for(const auto &s:asset->surfaces) if(s.water) note_water(o.world,s);
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,4);
#endif
        // Quantize the shared game phase for this view's selected LOD, not the high LOD's pose count.
        const auto poses=asset->surfaces.front().poses.size();
        const auto pose=poses?scenery_pose(unsigned(poses),scene.wind_phase(o)):0; if(pose==UINT_MAX) {complete=false;return;}
        XMFLOAT4X4 clip; XMStoreFloat4x4(&clip,XMLoadFloat4x4(&o.world)*XMLoadFloat4x4(&vp));
        if(!scenery_visible(asset->bounds,clip)) {
            // Wholly outside this view (every corner of the selected level's exact bounds beyond one clip plane): the
            // game's own draw of it would produce no pixels, so this view has decided the piece as well.
#ifdef XI12_SCENE_DEBUG
            if(!scene.keep_outside)
#endif
            if(view_id<3 && scene.view_requested) scene.record_view_selection(o,view_id);
#ifdef XI12_SCENE_DEBUG
            if(view_id==0) sample.outside.push_back(o.producer);
#endif
            return;
        }
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,5);
#endif
        const auto *buffers=upload(asset); if(!buffers) {complete=false;return;}
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,6);
#endif
        if(view_id<3 && scene.view_requested) scene.record_view_selection(o,view_id);
        if(view_id<3) {   // (how far the drawn land reaches: bounce light's grids)
            const bool box=o.world_bounds_ready && o.world_bounds_any;
            drawn_.min_x=(std::min)(drawn_.min_x,box?o.world_bounds.min.x:o.origin.x); drawn_.max_x=(std::max)(drawn_.max_x,box?o.world_bounds.max.x:o.origin.x);
            drawn_.min_z=(std::min)(drawn_.min_z,box?o.world_bounds.min.z:o.origin.z); drawn_.max_z=(std::max)(drawn_.max_z,box?o.world_bounds.max.z:o.origin.z);
        }
#ifdef XI12_SCENE_DEBUG
        if(view_id==0 && scene.view_compare) ++scene.view_owned_selection_visits;
#endif
#ifdef XI12_SCENE_DEBUG
        ++sample.lods[lod];
        if(view_id==0) sample.selected.push_back(o.producer);
        if((view_id==1 || view_id==2) && !o.local_lights_ready) sample.inherited.push_back(o.producer);
#endif
        const float x=o.origin.x-eye.x,y=o.origin.y-eye.y,z=o.origin.z-eye.z;
        for(unsigned s=0;s<asset->surfaces.size();++s) {
            const bool through=asset->surfaces[s].blend;
            auto &list=through && o.family!=SceneFamily::Transport?blend:opaque;
            list.push_back({&o,asset.get(),&buffers->surfaces[s],s,pose,x*x+y*y+z*z}); list.back().blend=through;
        }
    };
    scene.for_each_candidate(eye,scene.view_radius(),&vp,0,visit);
    std::stable_sort(blend.begin(),blend.end(),[](const Draw &a,const Draw &b){return a.distance>b.distance;});
    opaque.insert(opaque.end(),blend.begin(),blend.end());
#ifdef XI12_SCENE_DEBUG
    sample.surfaces=unsigned(opaque.size());
    if(scene.view_compare && view_id==0 && !opaque.empty()) {
        static unsigned audit_logs=0;
        if(audit_logs++<8) log("native: M1 audit select frame=%llu registry=%p visits=%u surfaces=%zu",r_->frame,&scene,scene.view_owned_selection_visits,opaque.size());
    }
#endif
    return opaque;
}
D3D12_SAMPLER_DESC SceneryRenderer::base_sampler(bool clamp,float mip_bias,bool filtered) const {
    auto sampler=samplers_[0];
    if(!sampler.MaxAnisotropy) { sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR; sampler.MaxLOD=FLT_MAX; sampler.MaxAnisotropy=1; sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER; }
    sampler.AddressU=sampler.AddressV=clamp?D3D12_TEXTURE_ADDRESS_MODE_CLAMP:D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    add_mip_bias(sampler,mip_bias);
    add_aniso(sampler,aniso_ && filtered);   // (the motion pass's cut-outs cover what the colour pass covers)
    return sampler;
}
bool SceneryRenderer::covers(const SceneRegistry &,const SceneObject &o) const {
    return owned_scenery_geometry(o) && o.local_lights_ready && o.area_input && o.area_input->ready;
}
bool SceneryRenderer::covers_eye(const SceneRegistry &,const SceneObject &o) const {
    return owned_scenery_geometry(o) && o.eye_local_lights_ready && o.area_input && o.area_input->ready;
}
#ifdef XI12_SCENE_DEBUG
void SceneryRenderer::dump_views(FILE *file) const {
    fprintf(file,",\"scenery_views\":[");
    for(unsigned i=0;i<views_.size();++i) {
        const auto &v=views_[i];
        fprintf(file,"%s{\"view\":%u,\"frame\":%llu,\"epoch\":%llu,\"lod_objects\":[%u,%u,%u],\"surfaces\":%u,\"eye\":[%.9g,%.9g,%.9g],\"clip\":[",i?",":"",i,v.frame,v.epoch,v.lods[0],v.lods[1],v.lods[2],v.surfaces,v.eye.x,v.eye.y,v.eye.z);
        for(unsigned n=0;n<16;++n) fprintf(file,"%s%.9g",n?",":"",reinterpret_cast<const float *>(&v.clip)[n]);
        fprintf(file,"],\"inherited_placements\":[");
        for(size_t n=0;n<v.inherited.size();++n) fprintf(file,"%s%u",n?",":"",unsigned(v.inherited[n]));
        fprintf(file,"],\"selected_placements\":[");
        for(size_t n=0;n<v.selected.size();++n) fprintf(file,"%s%u",n?",":"",unsigned(v.selected[n]));
        fprintf(file,"],\"outside_placements\":[");
        for(size_t n=0;n<v.outside.size();++n) fprintf(file,"%s%u",n?",":"",unsigned(v.outside[n]));
        fprintf(file,"]}");
    }
    fprintf(file,"]");
}
#endif
static void zc_statics_drop(Renderer &r);
void SceneryRenderer::shutdown() {
    if(!r_) return;
    join();   // (local zonecull w2: the worker's list goes with the next submission; then the thread ends)
    if(job_thread_) {
        InterlockedExchange(&job_quit_,1); InterlockedIncrement(&job_seq_); WakeByAddressSingle(const_cast<LONG *>(&job_seq_));
        thread_end(job_thread_,job_left_out_,2000);
        log("zonecull: w2 scenery worker stopped");
    }
    if(job_thread2_) {   // (local zonecull wx19)
        InterlockedIncrement(&job_seq2_); WakeByAddressSingle(const_cast<LONG *>(&job_seq2_));
        thread_end(job_thread2_,job_left_out2_,2000);
    }
    zc_crew.stop();   // (wx48)
    r_->zc_rec_release(rec_); r_->zc_rec_release(rec2_);
    zc_statics_drop(*r_);
    delete job_motion_draws_; job_motion_draws_=nullptr; delete job_motion_draws2_; job_motion_draws2_=nullptr;
    materials_.close(*r_);
    map_release(water_tex_); map_release(sheets_tex_); map_release(inside_tex_);
    material_grids_.destroy(device_);
    for(auto &[a,c]:assets_) r_->buffer_free(c.memory);
    assets_.clear(); for(auto &[key,p]:pipelines_) r_->release_later(p.Detach()); pipelines_.clear();
    r_->release_later(root_.Detach()); vs_.Reset(); ps_.Reset(); own_vs_.Reset(); own_ps_.Reset(); layer_ps_.Reset(); pipeline_attempted_ = false; uploaded_epoch_ = UINT64_MAX;
}

// (local zonecull: occlusion census) On a request (zc-occ.flag beside d3d8.dll, read once per 30 frames by
// hitch_frame_end), the main view's depth right after our scenery pass is copied out, and once the GPU is past the copy
// each selected piece's screen box (its selected level's bounds, nearest corner depth) is tested against it: hidden at
// full resolution, and against 16 and 64 pixel tiles' farthest depth (what a coarse depth pyramid could prove). Logged.
int zc_occ_request = 0;
namespace {
struct ZcOccItem { float x0,y0,x1,y1,zmin; bool close_in; unsigned surfaces,blend; bool culls=false; unsigned family=0; };
struct ZcOccPending {
    Microsoft::WRL::ComPtr<ID3D12Resource> rb; uint64_t fence=0; D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT rows=0;
    unsigned kind=0,width=0,height=0,draws=0; uint64_t frame=0; uint32_t list=0; bool lists=false; XMFLOAT3 eye{};
    std::vector<ZcOccItem> items; bool waiting=false;
};
ZcOccPending zc_occ;
template<class D> void zc_occ_begin(Renderer &r,Image &depth,unsigned width,unsigned height,const std::vector<D> &draws,
                  const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,const SceneRegistry &scene) {
    const auto rd=depth.res->GetDesc();
    if(rd.SampleDesc.Count>1) { log("zonecull: occlusion census: depth is multisampled (%u), skipped",rd.SampleDesc.Count); return; }
    auto &p=zc_occ; p={};
    UINT64 row_bytes=0,total=0;
    r.dev->GetCopyableFootprints(&rd,0,1,0,&p.fp,&p.rows,&row_bytes,&total);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type=D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC b{}; b.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; b.Width=total; b.Height=1; b.DepthOrArraySize=1; b.MipLevels=1;
    b.SampleDesc.Count=1; b.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if(FAILED(r.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&b,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&p.rb)))) { log("zonecull: occlusion census: no readback buffer"); return; }
    const auto df=format_info(depth.format).srv;
    p.kind=df==DXGI_FORMAT_R32_FLOAT?1:df==DXGI_FORMAT_R16_UNORM?2:0;
    p.width=width; p.height=height; p.draws=unsigned(draws.size()); p.frame=r.frame; p.eye=eye;
    p.list=scene.view_main_list; p.lists=scene.view_has_lists;
    // One item a piece (its draws follow each other in select's order only for solid ones: group by object).
    std::unordered_map<const SceneObject *,size_t> at;
    for(const auto &d:draws) {
        auto found=at.find(d.object);
        if(found==at.end()) {
            ZcOccItem it{FLT_MAX,FLT_MAX,-FLT_MAX,-FLT_MAX,FLT_MAX,false,0,0};
            it.family=unsigned(d.object->family); it.culls=!d.object->moving && (d.object->family==SceneFamily::Scenery || d.object->family==SceneFamily::Wind);
            XMFLOAT4X4 clip; XMStoreFloat4x4(&clip,XMLoadFloat4x4(&d.object->world)*XMLoadFloat4x4(&vp));
            const auto &bb=d.asset->bounds; const auto m=XMLoadFloat4x4(&clip);
            for(unsigned i=0;i<8;++i) {
                XMFLOAT4 q; XMStoreFloat4(&q,XMVector4Transform(XMVectorSet(i&1?bb.max.x:bb.min.x,i&2?bb.max.y:bb.min.y,i&4?bb.max.z:bb.min.z,1),m));
                if(!(q.w>1e-4f)) { it.close_in=true; continue; }
                const float x=(q.x/q.w*.5f+.5f)*float(width),y=(.5f-q.y/q.w*.5f)*float(height),z=q.z/q.w;
                it.x0=(std::min)(it.x0,x); it.x1=(std::max)(it.x1,x); it.y0=(std::min)(it.y0,y); it.y1=(std::max)(it.y1,y); it.zmin=(std::min)(it.zmin,z);
            }
            if(it.zmin<0) it.close_in=true;
            found=at.emplace(d.object,p.items.size()).first; p.items.push_back(it);
        }
        auto &it=p.items[found->second]; ++it.surfaces; it.blend+=d.asset->surfaces[d.surface].blend?1u:0u;
    }
    r.ensure_open();
    const auto before=depth.state;
    r.transition(depth.res,depth.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to{},from{};
    to.pResource=p.rb.Get(); to.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint=p.fp; to.PlacedFootprint.Offset=0;
    from.pResource=depth.res; from.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; from.SubresourceIndex=0;
    r.list->CopyTextureRegion(&to,0,0,0,&from,nullptr);
    r.transition(depth.res,depth.state,before);
    p.fence=r.pending_value(); p.waiting=true;
}
void zc_occ_finish(Renderer &r) {
    auto &p=zc_occ;
    if(!p.waiting || r.completed()<p.fence) return;
    p.waiting=false;
    const UINT W=(std::min)(p.width,p.fp.Footprint.Width),H=(std::min)(p.height,p.rows);
    void *mapped=nullptr; const D3D12_RANGE range{0,SIZE_T(p.fp.Footprint.RowPitch)*p.rows},none{};
    if(!W || !H || FAILED(p.rb->Map(0,&range,&mapped))) { log("zonecull: occlusion census: map failed"); p.rb.Reset(); return; }
    std::vector<float> z(size_t(W)*H);
    size_t sky=0; float lo=FLT_MAX,hi=-FLT_MAX;
    for(UINT y=0;y<H;++y) {
        const auto *row=static_cast<const uint8_t *>(mapped)+SIZE_T(p.fp.Footprint.RowPitch)*y;
        for(UINT x=0;x<W;++x) {
            float v;
            if(p.kind==1) memcpy(&v,row+4*x,4);
            else if(p.kind==2) { uint16_t u; memcpy(&u,row+2*x,2); v=float(u)/65535.f; }
            else { uint32_t u; memcpy(&u,row+4*x,4); v=float(u&0xFFFFFFu)/16777215.f; }
            z[size_t(y)*W+x]=v; sky+=v>=0.999999f; lo=(std::min)(lo,v); hi=(std::max)(hi,v);
        }
    }
    p.rb->Unmap(0,&none); p.rb.Reset();
    // Farthest depth over 16 and 64 pixel tiles.
    const auto tiles=[&](UINT t,std::vector<float> &out,UINT &tw,UINT &th) {
        tw=(W+t-1)/t; th=(H+t-1)/t; out.assign(size_t(tw)*th,0.f);
        for(UINT y=0;y<H;++y) for(UINT x=0;x<W;++x) { float &m=out[size_t(y/t)*tw+x/t]; m=(std::max)(m,z[size_t(y)*W+x]); }
    };
    std::vector<float> t16,t64; UINT w16,h16,w64,h64; tiles(16,t16,w16,h16); tiles(64,t64,w64,h64);
    const float eps=p.kind==2?2.f/65535.f:p.kind==1?1e-6f:2.f/16777215.f;
    unsigned objects=0,hid[3]{},close_in=0,outside=0; unsigned surf=0,hs[3]{},blend=0,hb[3]{}; unsigned cull_s=0,skip_s=0,fam_s[5]{};
    for(const auto &it:p.items) {
        ++objects; surf+=it.surfaces; blend+=it.blend;
        if(it.close_in) { ++close_in; continue; }
        const int x0=(std::max)(0,int(std::floor(it.x0))-1),x1=(std::min)(int(W)-1,int(std::ceil(it.x1))+1);
        const int y0=(std::max)(0,int(std::floor(it.y0))-1),y1=(std::min)(int(H)-1,int(std::ceil(it.y1))+1);
        if(x0>x1 || y0>y1) { ++outside; continue; }
        const float limit=it.zmin-eps;
        bool full=true;
        for(int y=y0;y<=y1 && full;++y) for(int x=x0;x<=x1;++x) if(z[size_t(y)*W+x]>=limit) { full=false; break; }
        const auto tiled=[&](const std::vector<float> &t,UINT tw,UINT s) {
            for(int y=y0/int(s);y<=y1/int(s);++y) for(int x=x0/int(s);x<=x1/int(s);++x) if(t[size_t(y)*tw+x]>=limit) return false;
            return true;
        };
        const bool b16=full && tiled(t16,w16,16),b64=b16 && tiled(t64,w64,64);
        const bool h[3]{full,b16,b64};
        for(unsigned k=0;k<3;++k) if(h[k]) { ++hid[k]; hs[k]+=it.surfaces; hb[k]+=it.blend; }
        if(full) { if(it.culls) cull_s+=it.surfaces; else { skip_s+=it.surfaces; fam_s[(std::min)(it.family,4u)]+=it.surfaces; } }
    }
    log("zonecull: occlusion census frame=%llu eye=%.1f,%.1f,%.1f list=%u lists=%d depth=%ux%u kind=%u sky=%.1f%% z=[%.6f,%.6f] "
        "objects=%u close_in=%u outside=%u surfaces=%u (blend %u); hidden full-res: objects=%u surfaces=%u (blend %u) = %.1f%% of surfaces; "
        "16px tiles: objects=%u surfaces=%u (%.1f%%); 64px tiles: objects=%u surfaces=%u (%.1f%%)",
        p.frame,p.eye.x,p.eye.y,p.eye.z,p.list,int(p.lists),W,H,p.kind,100.0*double(sky)/double(size_t(W)*H),lo,hi,
        objects,close_in,outside,surf,blend,hid[0],hs[0],hb[0],surf?100.0*hs[0]/surf:0.0,hid[1],hs[1],surf?100.0*hs[1]/surf:0.0,hid[2],hs[2],surf?100.0*hs[2]/surf:0.0);
    log("zonecull: occlusion census: hidden full-res surfaces the culler may drop (static Scenery/Wind) %u, it leaves %u (by family: scenery/wind moving %u+%u, fixed %u, transport %u, actor %u)",
        cull_s,skip_s,fam_s[0],fam_s[1],fam_s[2],fam_s[3],fam_s[4]);
    (void)r;
}
}

// (local zonecull: occlusion culling prototype) The main view's scenery depth, reduced on the GPU to the farthest depth
// of each 16 x 16 pixel tile right after our scenery pass and read back 1-3 frames later. A solid or see-through piece
// of the zone's static scenery whose box (its selected level's bounds, nearest corner) lies behind every tile it covers
// in that older frame, seen from that frame's camera, is not drawn. Only while the camera has not moved or turned since
// that frame (zone, size and camera checked), so nothing can appear late; the ray-traced scene, the selection's
// records and the bounce reach are untouched (they come from select). zc-cull.off beside d3d8.dll (or zc-ab.off)
// switches it off at the next 30th frame.
int zc_cull_off = 0;
int zc_cullmove_off = 0;   // (zc-cullmove.off beside d3d8.dll: only the still-camera culling, as c1c)
int zc_orbit = 0;          // (TEST ONLY: zc-orbit.flag beside d3d8.dll moves our scenery camera along a scripted path)
int zc_audit_request = 0;  // (zc-audit.flag beside d3d8.dll: every 30th frame one culling frame's culled pieces are checked)
namespace {
constexpr unsigned kZcTile=8;   // (pixels a side of a tile; c1b had 16)
// Moving camera (c1d): the depth's frame is 1-3 frames old. A point P hidden from that frame's eye E behind scenery
// whose nearest distance there is d stays hidden from an eye moved by t (|t| < d) as long as every ray within
// asin(|t|/d) of E->P also ends in front of P: the segment from the new eye to P, seen from E, never strays further
// from P's direction than that before it is nearer than any scenery there. So the box is tested in the OLD frame (turning
// alone changes nothing) against tiles over its screen box widened by that angle (with the off-centre stretch of a flat
// picture), the nearest scenery taken from the tiles' nearest depth over the widened box. What this cannot see: geometry
// that was itself hidden in the old frame (a hole behind a pillar) may show through a sliver of new parallax.
constexpr float kZcMoveMax=1.5f;     // (camera travel since the depth's frame, world units, above which nothing is culled)
constexpr float kZcTurnCos=0.866f;   // (and turn: 30 degrees)
struct ZcHizCount { uint64_t why[5]{}; float sample_d=0,sample_need=0,sample_zn=0; };   // (moving tests: outside the old picture, a tile not in front, scenery too near, not settled, culled)
struct ZcHiz : ZcHizCount {
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root; Microsoft::WRL::ComPtr<ID3D12PipelineState> pso; bool failed=false,built=false;
    UINT srv=UINT_MAX; Microsoft::WRL::ComPtr<ID3D12Resource> tiles; D3D12_RESOURCE_STATES tiles_state=D3D12_RESOURCE_STATE_COMMON; UINT64 tiles_bytes=0;
    struct Slot { Microsoft::WRL::ComPtr<ID3D12Resource> rb; UINT64 bytes=0; uint64_t fence=0,epoch=0; bool used=false; XMFLOAT4X4 vp{},view{}; UINT w=0,h=0,tw=0,th=0; };
    Slot slots[4]; unsigned next=0;
    std::vector<float> z,zn; XMFLOAT4X4 vp{},view{}; UINT w=0,h=0,tw=0,th=0; uint64_t epoch=0,fence=0; bool valid=false;
    XMFLOAT3 eye{}; float p11=1,p22=1,p33=1,p34=1,p43=0;   // (the depth's frame: its eye and projection)
    // per frame
    int mode=0; float t=0;   // (1 = same camera, 2 = moved by t)
    bool active=false; uint64_t frames=0,culling_frames=0,draws=0,culled=0,tests=0; double test_ms=0;
    uint64_t moving_frames=0,moving_draws=0,moving_culled=0; double moving_t=0;
};
ZcHiz zc_hiz;
bool zc_hiz_build(Renderer &r) {
    auto &h=zc_hiz; if(h.built) return !h.failed; h.built=true; h.failed=true;
    static const char cs[]=R"(
Texture2D<float> depth : register(t0);
RWByteAddressBuffer tiles : register(u0);
cbuffer C : register(b0) { uint width; uint height; uint tw; uint pad; };
groupshared uint m;
groupshared uint n;
[numthreads(T,T,1)] void main(uint3 g : SV_GroupID, uint3 t : SV_GroupThreadID, uint gi : SV_GroupIndex) {
  if (gi == 0) { m = 0; n = 0x7F7FFFFF; }
  GroupMemoryBarrierWithGroupSync();
  uint2 p = g.xy * T + t.xy;
  bool inside = p.x < width && p.y < height;
  float d = inside ? depth.Load(int3(p, 0)) : 0;
  InterlockedMax(m, asuint(max(d, 0)));
  if (inside) InterlockedMin(n, asuint(max(d, 0)));
  GroupMemoryBarrierWithGroupSync();
  if (gi == 0) tiles.Store2((g.y * tw + g.x) * 8, uint2(m, n));
})";
    Microsoft::WRL::ComPtr<ID3DBlob> code,error,sig;
    char tile[8]; snprintf(tile,sizeof tile,"%u",kZcTile); const D3D_SHADER_MACRO defines[2]{{"T",tile},{nullptr,nullptr}};
    if(FAILED(D3DCompile(cs,sizeof(cs)-1,"zonecull hiz",defines,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&error))) {
        log("zonecull: hiz shader: %s",error?static_cast<const char *>(error->GetBufferPointer()):"failed"); return false;
    }
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0};
    D3D12_ROOT_PARAMETER p[3]{};
    p[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[0].DescriptorTable={1,&range};
    p[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;
    p[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[2].Constants.Num32BitValues=4;
    D3D12_ROOT_SIGNATURE_DESC rs{}; rs.NumParameters=3; rs.pParameters=p;
    if(FAILED(D3D12SerializeRootSignature(&rs,D3D_ROOT_SIGNATURE_VERSION_1,&sig,&error)) ||
       FAILED(r.dev->CreateRootSignature(0,sig->GetBufferPointer(),sig->GetBufferSize(),IID_PPV_ARGS(&h.root)))) { log("zonecull: hiz root signature failed"); return false; }
    D3D12_COMPUTE_PIPELINE_STATE_DESC ps{}; ps.pRootSignature=h.root.Get(); ps.CS={code->GetBufferPointer(),code->GetBufferSize()};
    if(FAILED(r.dev->CreateComputePipelineState(&ps,IID_PPV_ARGS(&h.pso)))) { log("zonecull: hiz pipeline failed"); return false; }
    h.srv=r.srv_cpu.alloc(); if(h.srv==UINT_MAX) return false;
    h.failed=false; log("zonecull: occlusion culling ready (%u px tiles, farthest and nearest; moving camera up to %.1f units)",kZcTile,kZcMoveMax);
    return true;
}
bool zc_buffer(Renderer &r,UINT64 bytes,D3D12_HEAP_TYPE type,D3D12_RESOURCE_FLAGS flags,D3D12_RESOURCE_STATES state,Microsoft::WRL::ComPtr<ID3D12Resource> &out) {
    D3D12_HEAP_PROPERTIES heap{}; heap.Type=type;
    D3D12_RESOURCE_DESC b{}; b.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; b.Width=bytes; b.Height=1; b.DepthOrArraySize=1; b.MipLevels=1;
    b.SampleDesc.Count=1; b.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR; b.Flags=flags;
    return SUCCEEDED(r.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&b,state,nullptr,IID_PPV_ARGS(&out)));
}
// The newest reduction the GPU has finished becomes the one tested against.
void zc_hiz_collect(Renderer &r) {
    auto &h=zc_hiz; const uint64_t done=r.completed(); ZcHiz::Slot *best=nullptr;
    for(auto &s:h.slots) if(s.used && s.fence<=done && (!best || s.fence>best->fence)) best=&s;
    if(!best || (h.valid && best->fence==h.fence)) return;
    void *p=nullptr; const size_t n=size_t(best->tw)*best->th; const UINT64 bytes=UINT64(n)*8; const D3D12_RANGE range{0,SIZE_T(bytes)},none{};
    if(FAILED(best->rb->Map(0,&range,&p))) return;
    h.z.resize(n); h.zn.resize(n); const auto *u=static_cast<const float *>(p);
    for(size_t i=0;i<n;++i) { h.z[i]=u[2*i]; h.zn[i]=u[2*i+1]; }
    best->rb->Unmap(0,&none);
    h.vp=best->vp; h.view=best->view; h.w=best->w; h.h=best->h; h.tw=best->tw; h.th=best->th; h.epoch=best->epoch; h.fence=best->fence; h.valid=true;
    const XMMATRIX iv=XMMatrixInverse(nullptr,XMLoadFloat4x4(&h.view)); XMStoreFloat3(&h.eye,iv.r[3]);
    XMFLOAT4X4 proj; XMStoreFloat4x4(&proj,iv*XMLoadFloat4x4(&h.vp)); h.p11=fabsf(proj._11); h.p22=fabsf(proj._22); h.p33=proj._33; h.p34=proj._34; h.p43=proj._43;
    for(auto &s:h.slots) if(s.used && s.fence<=best->fence) s.used=false;   // (older finished ones are not wanted any more)
}
// After the main view's scenery: the reduction and its copy for a later frame.
// (local zonecull w2) rec: on the scenery worker's list, with the depth's state at the split (its field is the game
// thread's) and the job's submission as the slot's fence.
void zc_hiz_record(Renderer &r,Image &depth,UINT w,UINT h_,const XMFLOAT4X4 &vp,const XMFLOAT4X4 &view,uint64_t epoch,ZcRec *rec=nullptr,
                   D3D12_RESOURCE_STATES depth_state=D3D12_RESOURCE_STATE_COMMON) {
    auto &h=zc_hiz;
    if(!zc_hiz_build(r)) return;
    if(depth.res->GetDesc().SampleDesc.Count>1) return;
    ZcHiz::Slot *slot=nullptr; for(auto &s:h.slots) if(!s.used) { slot=&s; break; }
    if(!slot) return;   // (all four still in flight)
    const UINT tw=(w+kZcTile-1)/kZcTile,th=(h_+kZcTile-1)/kZcTile; const UINT64 bytes=UINT64(tw)*th*8;
    if(h.tiles_bytes<bytes) {
        if(h.tiles) r.release_later(h.tiles.Detach());
        h.tiles_state=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        if(!zc_buffer(r,bytes,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,h.tiles_state,h.tiles)) { h.failed=true; return; }
        h.tiles_bytes=bytes;
    }
    if(slot->bytes<bytes) {
        if(slot->rb) r.release_later(slot->rb.Detach());
        if(!zc_buffer(r,bytes,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_FLAG_NONE,D3D12_RESOURCE_STATE_COPY_DEST,slot->rb)) return;
        slot->bytes=bytes;
    }
    const auto df=format_info(depth.format).srv;
    D3D12_SHADER_RESOURCE_VIEW_DESC v{}; v.Format=df; v.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels=1;
    r.dev->CreateShaderResourceView(depth.res,&v,r.srv_cpu.at(h.srv)); r.srv_cpu.touch(h.srv);
    if(rec) {
        auto *l=rec->list;
        const auto bar=[&](ID3D12Resource *res,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
            if(from==to) return;
            D3D12_RESOURCE_BARRIER b{}; b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource=res;
            b.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; b.Transition.StateBefore=from; b.Transition.StateAfter=to;
            l->ResourceBarrier(1,&b);
        };
        bar(depth.res,depth_state,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        bar(h.tiles.Get(),h.tiles_state,D3D12_RESOURCE_STATE_UNORDERED_ACCESS); h.tiles_state=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        const D3D12_CPU_DESCRIPTOR_HANDLE table[1]{r.srv_cpu.at(h.srv)};
        l->SetComputeRootSignature(h.root.Get()); l->SetPipelineState(h.pso.Get());
        l->SetComputeRootDescriptorTable(0,r.zc_rec_srv_table(*rec,table,1));
        l->SetComputeRootUnorderedAccessView(1,h.tiles->GetGPUVirtualAddress());
        const UINT c[4]{w,h_,tw,0}; l->SetComputeRoot32BitConstants(2,4,c,0);
        l->Dispatch(tw,th,1);
        bar(h.tiles.Get(),h.tiles_state,D3D12_RESOURCE_STATE_COPY_SOURCE); h.tiles_state=D3D12_RESOURCE_STATE_COPY_SOURCE;
        l->CopyBufferRegion(slot->rb.Get(),0,h.tiles.Get(),0,bytes);
        bar(depth.res,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,depth_state);
        slot->used=true; slot->fence=rec->fence; slot->epoch=epoch; slot->vp=vp; slot->view=view; slot->w=w; slot->h=h_; slot->tw=tw; slot->th=th;
        return;
    }
    r.ensure_open(); auto *l=r.list;
    const auto before=depth.state;
    r.transition(depth.res,depth.state,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    r.transition(h.tiles.Get(),h.tiles_state,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const D3D12_CPU_DESCRIPTOR_HANDLE table[1]{r.srv_cpu.at(h.srv)};
    l->SetComputeRootSignature(h.root.Get()); l->SetPipelineState(h.pso.Get());
    l->SetComputeRootDescriptorTable(0,r.gpu_srv_table(table,1));
    l->SetComputeRootUnorderedAccessView(1,h.tiles->GetGPUVirtualAddress());
    const UINT c[4]{w,h_,tw,0}; l->SetComputeRoot32BitConstants(2,4,c,0);
    l->Dispatch(tw,th,1);
    r.transition(h.tiles.Get(),h.tiles_state,D3D12_RESOURCE_STATE_COPY_SOURCE);
    l->CopyBufferRegion(slot->rb.Get(),0,h.tiles.Get(),0,bytes);
    r.transition(depth.res,depth.state,before);
    slot->used=true; slot->fence=r.pending_value(); slot->epoch=epoch; slot->vp=vp; slot->view=view; slot->w=w; slot->h=h_; slot->tw=tw; slot->th=th;
}
// Whether this frame may cull, and how: 1 = the kept reduction is from this zone, this picture size and (nearly) this
// camera; 2 = the camera has moved by t (at most kZcMoveMax) and turned less than 30 degrees since (zc-cullmove.off: never).
int zc_hiz_usable(UINT w,UINT h_,const XMFLOAT4X4 &vp,const XMFLOAT4X4 &view,uint64_t epoch,float &t) {
    const auto &h=zc_hiz; t=0;
    if(!h.valid || h.epoch!=epoch || h.w!=w || h.h!=h_) return 0;
    // Same camera: every element of the view and of the view-projection within a small tolerance (position 1 cm,
    // direction ~0.03 degrees; the projection, the jitter aside, the same).
    bool same=true;
    for(unsigned i=0;i<16 && same;++i) {
        const float a=(&view._11)[i],b=(&h.view._11)[i]; if(fabsf(a-b)>(i>=12?0.01f:5e-4f)) same=false;
    }
    for(unsigned i=0;i<16 && same;++i) {
        const float a=(&vp._11)[i],b=(&h.vp._11)[i]; if(fabsf(a-b)>1e-3f*(std::max)(1.f,fabsf(b))) same=false;
    }
    if(same) return 1;
    if(zc_cullmove_off) return 0;
    XMFLOAT3 e; XMStoreFloat3(&e,XMMatrixInverse(nullptr,XMLoadFloat4x4(&view)).r[3]);
    const float dx=e.x-h.eye.x,dy=e.y-h.eye.y,dz=e.z-h.eye.z; t=sqrtf(dx*dx+dy*dy+dz*dz);
    if(!(t<=kZcMoveMax)) return 0;
    const float an=sqrtf(view._13*view._13+view._23*view._23+view._33*view._33),bn=sqrtf(h.view._13*h.view._13+h.view._23*h.view._23+h.view._33*h.view._33);
    const float c=(view._13*h.view._13+view._23*h.view._23+view._33*h.view._33)/(an*bn);   // (the view direction then and now)
    if(!(c>=kZcTurnCos)) return 0;
    return 2;
}
// (local zonecull wx12) A row's tiles from x on, four at a time while they last (x moves past them): false when one
// reaches to the limit.
inline bool zc_row_behind(const float *row,int &x,int last,float limit) {
    const __m128 l=_mm_set1_ps(limit);
    for(;x+3<=last;x+=4) if(_mm_movemask_ps(_mm_cmpge_ps(_mm_loadu_ps(row+x),l))) return false;
    return true;
}
// (local zonecull wx12) The box's eight corners on the kept reduction's screen, four at a time, in the same order of
// operations as one by one. False: a corner at or behind the eye.
bool zc_hiz_box(const SceneObject &o,const CasterBounds &bb,float &x0,float &y0,float &x1,float &y1,float &zmin) {
    const auto &h=zc_hiz;
    const XMMATRIX m=XMLoadFloat4x4(&o.world)*XMLoadFloat4x4(&h.vp);
    const __m128 bx=_mm_setr_ps(bb.min.x,bb.max.x,bb.min.x,bb.max.x),by=_mm_setr_ps(bb.min.y,bb.min.y,bb.max.y,bb.max.y);
    const __m128 bz[2]{_mm_set1_ps(bb.min.z),_mm_set1_ps(bb.max.z)};
    const auto row=[&](const __m128 &z,const __m128 &r0,const __m128 &r1,const __m128 &r2,const __m128 &r3) {
        return _mm_add_ps(_mm_add_ps(_mm_add_ps(r3,_mm_mul_ps(z,r2)),_mm_mul_ps(by,r1)),_mm_mul_ps(bx,r0));
    };
    #define ZC_ROW(z,k) row(z,_mm_shuffle_ps(m.r[0],m.r[0],k*0x55),_mm_shuffle_ps(m.r[1],m.r[1],k*0x55),_mm_shuffle_ps(m.r[2],m.r[2],k*0x55),_mm_shuffle_ps(m.r[3],m.r[3],k*0x55))
    const __m128 one=_mm_set1_ps(1.f),half=_mm_set1_ps(.5f),W=_mm_set1_ps(float(h.w)),H=_mm_set1_ps(float(h.h)),eps=_mm_set1_ps(1e-4f);
    __m128 lx=_mm_set1_ps(FLT_MAX),ly=lx,lz=lx,hx=_mm_set1_ps(-FLT_MAX),hy=hx;
    for(const __m128 &z:bz) {
        const __m128 w=ZC_ROW(z,3);
        if(_mm_movemask_ps(_mm_cmpgt_ps(w,eps))!=15) return false;
        const __m128 iw=_mm_div_ps(one,w);
        const __m128 x=_mm_mul_ps(_mm_add_ps(_mm_mul_ps(_mm_mul_ps(ZC_ROW(z,0),iw),half),half),W);
        const __m128 y=_mm_mul_ps(_mm_sub_ps(half,_mm_mul_ps(_mm_mul_ps(ZC_ROW(z,1),iw),half)),H);
        lx=_mm_min_ps(x,lx); hx=_mm_max_ps(x,hx); ly=_mm_min_ps(y,ly); hy=_mm_max_ps(y,hy); lz=_mm_min_ps(_mm_mul_ps(ZC_ROW(z,2),iw),lz);
    }
    #undef ZC_ROW
    const auto least=[](__m128 v) { v=_mm_min_ps(v,_mm_movehl_ps(v,v)); return _mm_cvtss_f32(_mm_min_ss(v,_mm_shuffle_ps(v,v,1))); };
    const auto most=[](__m128 v) { v=_mm_max_ps(v,_mm_movehl_ps(v,v)); return _mm_cvtss_f32(_mm_max_ss(v,_mm_shuffle_ps(v,v,1))); };
    x0=least(lx); y0=least(ly); zmin=least(lz); x1=most(hx); y1=most(hy);
    return true;
}
bool zc_hiz_hidden(const SceneObject &o,const CasterBounds &bb,ZcHizCount &count) {   // (count: the calling thread's own)
    const auto &h=zc_hiz;
    if(o.moving || (o.family!=SceneFamily::Scenery && o.family!=SceneFamily::Wind)) return false;
    float x0=FLT_MAX,y0=FLT_MAX,x1=-FLT_MAX,y1=-FLT_MAX,zmin=FLT_MAX;
    const bool at_once=!(zc_p2_off&1024);
    if(at_once && !zc_hiz_box(o,bb,x0,y0,x1,y1,zmin)) return false;
    if(!at_once) {
      XMFLOAT4X4 clip; XMStoreFloat4x4(&clip,XMLoadFloat4x4(&o.world)*XMLoadFloat4x4(&h.vp));
      const auto m=XMLoadFloat4x4(&clip);
      for(unsigned i=0;i<8;++i) {
        XMFLOAT4 q; XMStoreFloat4(&q,XMVector4Transform(XMVectorSet(i&1?bb.max.x:bb.min.x,i&2?bb.max.y:bb.min.y,i&4?bb.max.z:bb.min.z,1),m));
        if(!(q.w>1e-4f)) return false;
        const float iw=1.f/q.w,x=(q.x*iw*.5f+.5f)*float(h.w),y=(.5f-q.y*iw*.5f)*float(h.h),z=q.z*iw;
        x0=(std::min)(x0,x); x1=(std::max)(x1,x); y0=(std::min)(y0,y); y1=(std::max)(y1,y); zmin=(std::min)(zmin,z);
      }
    }
    if(!(zmin>0.f) || !(zmin<=1.f)) return false;
    const int T=int(kZcTile);
    const float limit=zmin-4e-6f;
    if(h.mode!=2) {
        const int tx0=(std::max)(0,(int(std::floor(x0))-2)/T),tx1=(std::min)(int(h.tw)-1,(int(std::ceil(x1))+2)/T);
        const int ty0=(std::max)(0,(int(std::floor(y0))-2)/T),ty1=(std::min)(int(h.th)-1,(int(std::ceil(y1))+2)/T);
        if(tx0>tx1 || ty0>ty1) return false;
        for(int y=ty0;y<=ty1;++y) { const float *row=h.z.data()+size_t(y)*h.tw; int x=tx0; if(at_once && !zc_row_behind(row,x,tx1,limit)) return false; for(;x<=tx1;++x) if(row[x]>=limit) return false; }
        return true;
    }
    // Moved camera (see kZcMoveMax): the box widened by ex pixels must lie in the old picture and behind every tile there;
    // ex grows until it covers the angle the nearest scenery found in it allows.
    const float W=float(h.w),H=float(h.h),f=(std::max)(h.p11*W*.5f,h.p22*H*.5f),t=h.t;
    float ex=2.f;
    for(int pass=0;pass<4;++pass) {
        const float rx0=x0-ex,rx1=x1+ex,ry0=y0-ex,ry1=y1+ex;
        if(!(rx0>=0.f) || !(ry0>=0.f) || !(rx1<=W) || !(ry1<=H)) { ++count.why[0]; return false; }
        const int tx0=int(rx0)/T,tx1=(std::min)(int(h.tw)-1,int(std::ceil(rx1))/T);
        const int ty0=int(ry0)/T,ty1=(std::min)(int(h.th)-1,int(std::ceil(ry1))/T);
        float zn=FLT_MAX;
        for(int y=ty0;y<=ty1;++y) {
            const float *row=h.z.data()+size_t(y)*h.tw,*near_row=h.zn.data()+size_t(y)*h.tw;
            int x=tx0;
            if(at_once) {
                const int first=x;
                if(!zc_row_behind(row,x,tx1,limit)) { ++count.why[1]; return false; }
                if(x>first) {
                    __m128 v=_mm_loadu_ps(near_row+first); for(int k=first+4;k<x;k+=4) v=_mm_min_ps(v,_mm_loadu_ps(near_row+k));
                    v=_mm_min_ps(v,_mm_movehl_ps(v,v)); zn=(std::min)(zn,_mm_cvtss_f32(_mm_min_ss(v,_mm_shuffle_ps(v,v,1))));
                }
            }
            for(;x<=tx1;++x) { if(row[x]>=limit) { ++count.why[1]; return false; } zn=(std::min)(zn,near_row[x]); }
        }
        const float d=h.p43/(zn-h.p33/h.p34);   // (the nearest scenery there, along the old view axis: clip w; p34 = -1 for a right-handed projection)
        count.sample_d=d; count.sample_zn=zn;
        if(!(d>2.f*t)) { ++count.why[2]; return false; }
        const float ax=(std::max)(fabsf(rx0/W*2.f-1.f),fabsf(rx1/W*2.f-1.f))/h.p11,ay=(std::max)(fabsf(ry0/H*2.f-1.f),fabsf(ry1/H*2.f-1.f))/h.p22;
        const float need=2.f+f*(1.f+ax*ax+ay*ay)*t/sqrtf(d*d-t*t);
        count.sample_need=need;
        if(need<=ex) { ++count.why[4]; return true; }
        ex=need*1.05f;
    }
    ++count.why[3]; return false;
}
bool zc_hiz_hidden(const SceneObject &o,const CasterBounds &bb) { return zc_hiz_hidden(o,bb,zc_hiz); }
const ZcHiz *zc_cull_now=nullptr;
// (TEST ONLY, zc-orbit.flag) Our scenery's camera moved from the game's along a scripted path: sideways 3 units and
// forward 1.5 at up to ~4.8 units a second each, turning +-14 degrees. Only our scenery pass and its culling see it.
// #define ZC_ORBIT_TEST 1   // (TEST BUILDS ONLY: zc-orbit.flag scripted camera; off in builds meant for the user)
#ifdef ZC_ORBIT_TEST
void zc_orbit_apply(XMFLOAT4X4 &vp,XMFLOAT4X4 &view,XMFLOAT3 &eye) {
    static LARGE_INTEGER start{}; LARGE_INTEGER now,f; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    if(!start.QuadPart) start=now;
    const float s=float(zc_orbit)*float(double(now.QuadPart-start.QuadPart)/double(f.QuadPart));   // (zc_orbit 3: three times as fast)
    const float dx=3.f*sinf(1.6f*s),dz=1.5f*sinf(3.2f*s),yaw=.25f*sinf(1.3f*s);
    const XMMATRIX v=XMLoadFloat4x4(&view),proj=XMMatrixInverse(nullptr,v)*XMLoadFloat4x4(&vp);
    const XMMATRIX v2=v*XMMatrixTranslation(-dx,0,-dz)*XMMatrixRotationY(yaw);
    XMStoreFloat4x4(&view,v2); XMStoreFloat4x4(&vp,v2*proj); XMStoreFloat3(&eye,XMMatrixInverse(nullptr,v2).r[3]);
}
#endif
// (zc-audit.flag) Each culled piece of one culling frame, checked against that same frame's full depth once the GPU is
// past it: "proven" when every pixel of its screen box (this frame's camera) is nearer than its nearest corner;
// "unproven" otherwise; "behind" when some pixel there is farther than its farthest corner (something behind all of
// it shows inside its box: likely missing). With a still camera every cull is proven by construction (the control).
struct ZcAuditBox { float x0,y0,x1,y1,zmin,zmax; bool close_in; };
struct ZcAudit {
    std::vector<std::pair<const SceneObject *,const SceneryAsset *>> culled; bool want=false;
    Microsoft::WRL::ComPtr<ID3D12Resource> rb; uint64_t fence=0,frame=0; D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT rows=0;
    unsigned kind=0,width=0,height=0; int mode=0; float t=0; std::vector<ZcAuditBox> boxes; bool waiting=false;
};
ZcAudit zc_audit;
void zc_audit_begin(Renderer &r,Image &depth,unsigned width,unsigned height,const XMFLOAT4X4 &vp,int mode,float t) {
    auto &a=zc_audit; a.boxes.clear();
    const auto rd=depth.res->GetDesc();
    if(rd.SampleDesc.Count>1) return;
    UINT64 row_bytes=0,total=0; r.dev->GetCopyableFootprints(&rd,0,1,0,&a.fp,&a.rows,&row_bytes,&total);
    if(!a.rb || a.rb->GetDesc().Width<total) {
        a.rb.Reset();
        if(!zc_buffer(r,total,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_FLAG_NONE,D3D12_RESOURCE_STATE_COPY_DEST,a.rb)) { log("zonecull: audit: no readback buffer"); return; }
    }
    const auto df=format_info(depth.format).srv;
    a.kind=df==DXGI_FORMAT_R32_FLOAT?1:df==DXGI_FORMAT_R16_UNORM?2:0; a.width=width; a.height=height; a.mode=mode; a.t=t; a.frame=r.frame;
    for(const auto &[o,asset]:a.culled) {
        ZcAuditBox b{FLT_MAX,FLT_MAX,-FLT_MAX,-FLT_MAX,FLT_MAX,-FLT_MAX,false};
        XMFLOAT4X4 clip; XMStoreFloat4x4(&clip,XMLoadFloat4x4(&o->world)*XMLoadFloat4x4(&vp)); const auto m=XMLoadFloat4x4(&clip);
        const auto &bb=asset->bounds;
        for(unsigned i=0;i<8;++i) {
            XMFLOAT4 q; XMStoreFloat4(&q,XMVector4Transform(XMVectorSet(i&1?bb.max.x:bb.min.x,i&2?bb.max.y:bb.min.y,i&4?bb.max.z:bb.min.z,1),m));
            if(!(q.w>1e-4f)) { b.close_in=true; continue; }
            const float x=(q.x/q.w*.5f+.5f)*float(width),y=(.5f-q.y/q.w*.5f)*float(height),z=q.z/q.w;
            b.x0=(std::min)(b.x0,x); b.x1=(std::max)(b.x1,x); b.y0=(std::min)(b.y0,y); b.y1=(std::max)(b.y1,y); b.zmin=(std::min)(b.zmin,z); b.zmax=(std::max)(b.zmax,z);
        }
        a.boxes.push_back(b);
    }
    r.ensure_open();
    const auto before=depth.state;
    r.transition(depth.res,depth.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to{},from{};
    to.pResource=a.rb.Get(); to.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint=a.fp; to.PlacedFootprint.Offset=0;
    from.pResource=depth.res; from.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; from.SubresourceIndex=0;
    r.list->CopyTextureRegion(&to,0,0,0,&from,nullptr);
    r.transition(depth.res,depth.state,before);
    a.fence=r.pending_value(); a.waiting=true;
}
void zc_audit_finish(Renderer &r) {
    auto &a=zc_audit;
    if(!a.waiting || r.completed()<a.fence) return;
    a.waiting=false;
    const UINT W=(std::min)(a.width,a.fp.Footprint.Width),H=(std::min)(a.height,a.rows);
    void *mapped=nullptr; const D3D12_RANGE range{0,SIZE_T(a.fp.Footprint.RowPitch)*a.rows},none{};
    if(!W || !H || FAILED(a.rb->Map(0,&range,&mapped))) { log("zonecull: audit: map failed"); return; }
    std::vector<float> z(size_t(W)*H);
    for(UINT y=0;y<H;++y) {
        const auto *row=static_cast<const uint8_t *>(mapped)+SIZE_T(a.fp.Footprint.RowPitch)*y;
        for(UINT x=0;x<W;++x) {
            float v;
            if(a.kind==1) memcpy(&v,row+4*x,4);
            else if(a.kind==2) { uint16_t u; memcpy(&u,row+2*x,2); v=float(u)/65535.f; }
            else { uint32_t u; memcpy(&u,row+4*x,4); v=float(u&0xFFFFFFu)/16777215.f; }
            z[size_t(y)*W+x]=v;
        }
    }
    a.rb->Unmap(0,&none);
    constexpr UINT S=8; const UINT tw=(W+S-1)/S,th=(H+S-1)/S; std::vector<float> tmax(size_t(tw)*th,0.f);
    for(UINT y=0;y<H;++y) for(UINT x=0;x<W;++x) { float &m=tmax[size_t(y/S)*tw+x/S]; m=(std::max)(m,z[size_t(y)*W+x]); }
    const float eps=a.kind==2?2.f/65535.f:a.kind==1?1e-6f:2.f/16777215.f;
    unsigned close_in=0,offscreen=0,proven=0,unproven=0,behind=0; uint64_t unproven_px=0,behind_px=0; unsigned max_behind_px=0;
    for(const auto &b:a.boxes) {
        if(b.close_in) { ++close_in; continue; }
        // (pixels whose centre lies in the box, widened by half a pixel for the camera jitter)
        const int x0=(std::max)(0,int(std::ceil(b.x0-1.f))),x1=(std::min)(int(W)-1,int(std::floor(b.x1)));
        const int y0=(std::max)(0,int(std::ceil(b.y0-1.f))),y1=(std::min)(int(H)-1,int(std::floor(b.y1)));
        if(x0>x1 || y0>y1) { ++offscreen; continue; }
        const float limit=b.zmin-eps,far_limit=b.zmax+eps; unsigned up=0,bp=0;
        for(int ty=y0/int(S);ty<=y1/int(S);++ty) for(int tx=x0/int(S);tx<=x1/int(S);++tx) {
            if(tmax[size_t(ty)*tw+tx]<limit) continue;
            for(int y=(std::max)(y0,ty*int(S));y<=(std::min)(y1,ty*int(S)+int(S)-1);++y) for(int x=(std::max)(x0,tx*int(S));x<=(std::min)(x1,tx*int(S)+int(S)-1);++x) {
                const float v=z[size_t(y)*W+x]; up+=v>=limit; bp+=v>=far_limit;
            }
        }
        if(up) { ++unproven; unproven_px+=up; } else ++proven;
        if(bp) { ++behind; behind_px+=bp; max_behind_px=(std::max)(max_behind_px,bp); }
    }
    log("zonecull: audit frame=%llu mode=%s t=%.3f culled=%zu close_in=%u offscreen=%u proven=%u unproven=%u (%llu px) behind=%u (%llu px, most %u)",
        a.frame,a.mode==2?"moving":"still",a.t,a.boxes.size(),close_in,offscreen,proven,unproven,(unsigned long long)unproven_px,behind,(unsigned long long)behind_px,max_behind_px);
}
}
// Teardown: what the culling and its checks hold of this device (a game started again in the same process makes another).
static void zc_statics_drop(Renderer &r) {
    auto &h=zc_hiz;
    r.release_later(h.pso.Detach()); r.release_later(h.root.Detach()); r.release_later(h.tiles.Detach());
    for(auto &s:h.slots) r.release_later(s.rb.Detach());
    if(h.srv!=UINT_MAX) r.srv_cpu.release(h.srv);
    r.release_later(zc_audit.rb.Detach()); r.release_later(zc_occ.rb.Detach());
    zc_hiz={}; zc_audit={}; zc_occ={}; zc_cull_now=nullptr;
}
bool SceneryRenderer::render(const SceneRegistry &scene,Image &color,Image &depth,const XMFLOAT4X4 &vp_in,const XMFLOAT3 &eye_in,const ZoneLight *light,const XMFLOAT4X4 &view_in,const LookShift &shift,bool defer) {
    if(!r_ || !color.res || !depth.res) return false;
    r_->ensure_open(); r_->transition(color.res,color.state,D3D12_RESOURCE_STATE_RENDER_TARGET); r_->transition(depth.res,depth.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
    const auto df=format_info(depth.format).srv;
    SceneryTarget target{color.real_width(),color.real_height(),color.res->GetDesc().Format,   // the picture's real size
        df==DXGI_FORMAT_R16_UNORM?DXGI_FORMAT_D16_UNORM:df==DXGI_FORMAT_R32_FLOAT?DXGI_FORMAT_D32_FLOAT:DXGI_FORMAT_D24_UNORM_S8_UINT,
        color.rtv_handle(device_,0),depth.dsv_handle(device_)};
    target.jitter[0]=shift.x; target.jitter[1]=shift.y; target.mip_bias=shift.bias;   // (main view only)
    XMFLOAT4X4 vp=vp_in,view=view_in; XMFLOAT3 eye=eye_in;
#ifdef ZC_ORBIT_TEST
    if(zc_orbit && target.view_id==0) zc_orbit_apply(vp,view,eye);   // (TEST ONLY)
#endif
    zc_occ_finish(*r_); zc_audit_finish(*r_);
    const bool cull=!zc_cull_off && !zc_ab_off && target.view_id==0;
    zc_hiz.mode=0; zc_hiz.t=0;
    if(cull) {
        zc_hiz_collect(*r_); float t=0;
        if(const int mode=zc_hiz_usable(target.width,target.height,vp,view,scene.epoch,t)) { zc_hiz.mode=mode; zc_hiz.t=t; zc_cull_now=&zc_hiz; }
    }
    zc_audit.culled.clear(); zc_audit.want=zc_audit_request && !zc_audit.waiting && zc_cull_now;
    // (local zonecull w2) The pass's game-thread half here; its draw recording on the scenery worker when the caller and
    // the frame allow it (no sun's, bounce light's, maps' or water's work, no zone preload, nothing missing, the last job
    // complete), else right here as before.
    LARGE_INTEGER wq0,wq1,wq2,wf; QueryPerformanceCounter(&wq0); QueryPerformanceFrequency(&wf);
    PassState p; const bool prepared=prepare_pass(scene,target,vp,eye,view,p);
    zc_cull_now=nullptr;
    QueryPerformanceCounter(&wq1); const double a_ms=1e3*double(wq1.QuadPart-wq0.QuadPart)/double(wf.QuadPart);
    if(target.view_id==0) {
        w2_log(); ++w2_frames_; w2_a_ms_+=a_ms;
        // (local zonecull w2d: the sun's, bounce light's, maps' and water's work goes too, unless zc-w2d.off)
        const bool other=zc_audit.want || zc_occ_request || (zc_w2d_off && (sun_ || bounce_on_ || p.maps || p.wet)) ||
            (p.maps && !p.premapped) || !r_->zc_idle()
#ifdef XI12_SCENE_DEBUG
            || trace_
#endif
            ;
        if(!prepared) ++w2_other_;
        else if(zc_w2_off || zc_w2a_off) ++w2_off_;
        else if(!defer) ++w2_nodefer_;
        else if(p.report) ++w2_report_;
        else if(!p.complete || p.missing_textures) ++w2_incomplete_;
        else if(!job_last_ok_) { ++w2_lastbad_; job_last_ok_=true; }   // (one frame here after a bad job, then the worker again)
        else if(other) ++w2_other_;
        else if(post_job(scene,target,vp,eye,light,view,p,depth,cull,a_ms)) {
            if(sun_) ++w2_sun_;
            if(!cull) zc_hiz.valid=false;
            zc_audit.want=false; zc_audit.culled.clear();
            return true;   // (drawn: the game's own scenery is left out as for a pass drawn here)
        }
        else ++w2_other_;
    }
    const bool drawn=prepared && record_pass(scene,target,vp,eye,light,view,p,nullptr);
    if(target.view_id==0) {
        QueryPerformanceCounter(&wq2); const double b_ms=1e3*double(wq2.QuadPart-wq1.QuadPart)/double(wf.QuadPart);
        w2_inline_b_ms_+=b_ms;
        if(r_->frame_times) r_->frame_times->w2(0,float(a_ms),float(b_ms),0.f);
    }
    if(drawn && zc_audit.want && !zc_audit.culled.empty()) { zc_audit_request=0; zc_audit_begin(*r_,depth,target.width,target.height,vp,zc_hiz.mode,zc_hiz.t); }
    zc_audit.want=false; zc_audit.culled.clear();
    if(drawn && cull) zc_hiz_record(*r_,depth,target.width,target.height,vp,view,scene.epoch);
    if(!cull) zc_hiz.valid=false;
    if(drawn && zc_occ_request && target.view_id==0 && !zc_occ.waiting) { zc_occ_request=0; zc_occ_begin(*r_,depth,target.width,target.height,sorted_,vp,eye,scene); }
    return drawn;
}
bool SceneryRenderer::render(const SceneRegistry &scene,const SceneryTarget &target,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,const ZoneLight *light,const XMFLOAT4X4 &view) {
    PassState p;
    return prepare_pass(scene,target,vp,eye,view,p) && record_pass(scene,target,vp,eye,light,view,p,nullptr);
}
bool SceneryRenderer::prepare_pass(const SceneRegistry &scene,const SceneryTarget &target,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,const XMFLOAT4X4 &view,PassState &p) {
    if(!r_ || !pipeline()) return false;
    for(auto i=assets_.begin();i!=assets_.end();) {
        if(i->second.owner.expired()) { r_->buffer_free(i->second.memory); i=assets_.erase(i); } else ++i;
    }
    const bool report=uploaded_epoch_!=scene.epoch || uploaded_surface_version_!=scene.surface_version;
    if(report) {
        LARGE_INTEGER preload_started,preload_ended,preload_frequency; QueryPerformanceCounter(&preload_started);
        unsigned admitted=0,ready=0;
        for(const auto &[key,asset]:scene.surface_assets) {
            if(!asset->covered || asset->empty) continue;
            ++admitted; if(!upload(asset)) continue; ++ready;
            for(const auto &s:asset->surfaces) for(auto *t:{s.texture.Get(),s.normal_map.Get()}) if(t) static_cast<Texture8 *>(t)->img.upload_dirty(device_);
        }
        uploaded_epoch_=scene.epoch;
        uploaded_surface_version_=scene.surface_version;
        QueryPerformanceCounter(&preload_ended); QueryPerformanceFrequency(&preload_frequency);
        log("native: scenery zone preload epoch=%llu assets=%u/%u (all resident LODs/poses) ms=%.2f",scene.epoch,ready,admitted,
            1e3*double(preload_ended.QuadPart-preload_started.QuadPart)/double(preload_frequency.QuadPart));
    }
    bool complete=true; const auto &selected=select(scene,vp,eye,target.view_id,complete);
    // (local zonecull change) The solid surfaces grouped by asset, surface and pose, so that the draws of one asset's
    // surface follow each other and share their pipeline, views and buffers; the see-through ones after them, as selected.
    static const bool group_draws=cfg_int("native.zc_group",1)!=0;
    auto &opaque=sorted_;
    // (local zonecull wx12) Grouped by piece: a piece's solid surfaces follow each other in select's list, so it is the
    // pieces that are put in order (by model, then as below) and each model's surfaces written out after them, the same
    // order as sorting every draw, with the hidden pieces left out before it. (hidden_draws: how many draws those had.)
    const bool by_piece=group_draws && !zc_ab_off && !(zc_p2_off&512);
    size_t hidden_draws=0;
    if(!by_piece) opaque.assign(selected.begin(),selected.end());
    // (local zonecull p2) The occlusion answer once per piece and model, here where a piece's surfaces follow each other
    // (after the grouping below they lie apart, and each was tested again); the same answer, used where it was.
    const bool zc_memo=target.view_id==0 && zc_cull_now && !zc_ab_off && !(zc_p2_off&32);
    double zc_memo_ms=0;
    if(by_piece) {
        struct Piece { uint64_t key; float distance; uint32_t first,count; };
        static std::vector<Piece> pieces; static std::vector<uint32_t> through;   // (the game thread's)
        pieces.clear(); through.clear(); opaque.clear();
        const Draw *const from=selected.data(); const size_t n=selected.size();
        LARGE_INTEGER t0{},t1,f; if(zc_memo) QueryPerformanceCounter(&t0);
        const SceneObject *last=nullptr; const SceneryAsset *last_asset=nullptr; bool hidden=false;
        // (wx48) The occlusion tests first, by several threads: they read the old depth's tiles and the pieces, and each
        // writes its own answer. What they count is each chunk's own, added up after.
        static std::vector<uint32_t> tests; static std::vector<uint8_t> answers;
        const bool ahead=zc_memo && !(zc_p2_off&4194304); size_t test=0;
        if(ahead) {
            tests.clear();
            for(size_t i=0;i<n;++i) if(!i || from[i].object!=from[i-1].object || from[i].asset!=from[i-1].asset) tests.push_back(uint32_t(i));
            answers.resize(tests.size());
            constexpr size_t kChunk=64; static std::vector<ZcHizCount> counts; counts.assign((tests.size()+kChunk-1)/kChunk,{});
            zc_crew.run(tests.size(),kChunk,true,[&](size_t a,size_t b) {
                ZcHizCount count;
                for(size_t k=a;k<b;++k) { const Draw &d=from[tests[k]]; answers[k]=zc_hiz_hidden(*d.object,d.asset->bounds,count); }
                counts[a/kChunk]=count;
            });
            for(const auto &c:counts) { for(int k=0;k<5;++k) zc_hiz.why[k]+=c.why[k]; if(c.sample_d!=0) { zc_hiz.sample_d=c.sample_d; zc_hiz.sample_zn=c.sample_zn; zc_hiz.sample_need=c.sample_need; } }
        }
        for(size_t i=0,j;i<n;i=j) {
            const Draw &d=from[i];
            for(j=i+1;j<n && from[j].object==d.object && from[j].asset==d.asset && from[j].blend==d.blend;) ++j;
            if(zc_memo && (d.object!=last || d.asset!=last_asset)) {
                last=d.object; last_asset=d.asset; hidden=ahead ? answers[test++]!=0 : zc_hiz_hidden(*d.object,d.asset->bounds); ++zc_hiz.tests;
                if(hidden && zc_audit.want) zc_audit.culled.emplace_back(d.object,d.asset);
            }
            if(hidden) hidden_draws+=j-i;
            else if(d.blend) for(size_t k=i;k<j;++k) through.push_back(uint32_t(k));
            else pieces.push_back({uint64_t(uint32_t(uintptr_t(d.asset)))<<32 | uint64_t((std::min)(d.pose,0xffffu))<<16 |
                uint64_t(uint8_t(d.object->alpha_mode))<<8 | uint64_t(d.object->reverse_cull),d.distance,uint32_t(i),uint32_t(j-i)});
        }
        if(zc_memo) { QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f); zc_memo_ms=1e3*double(t1.QuadPart-t0.QuadPart)/double(f.QuadPart); }
        std::sort(pieces.begin(),pieces.end(),[](const Piece &a,const Piece &b) { return a.key!=b.key ? a.key<b.key : a.distance<b.distance; });
        opaque.reserve(n);
        for(size_t g=0,e;g<pieces.size();g=e) {
            uint32_t most=0;
            for(e=g;e<pieces.size() && pieces[e].key>>32==pieces[g].key>>32;++e) most=(std::max)(most,pieces[e].count);
            for(uint32_t s=0;s<most;++s) for(size_t k=g;k<e;++k) if(s<pieces[k].count) opaque.push_back(from[pieces[k].first+s]);
        }
        for(const uint32_t k:through) opaque.push_back(from[k]);
    }
    if(zc_memo && !by_piece) {
        LARGE_INTEGER t0,t1,f; QueryPerformanceCounter(&t0);
        auto &h=zc_hiz; const SceneObject *last=nullptr; const SceneryAsset *last_asset=nullptr; bool hidden=false;
        for(auto &d:opaque) {
            if(d.object!=last || d.asset!=last_asset) {
                last=d.object; last_asset=d.asset; hidden=zc_hiz_hidden(*d.object,d.asset->bounds); ++h.tests;
                if(hidden && zc_audit.want) zc_audit.culled.emplace_back(d.object,d.asset);
            }
            d.zc_hide=hidden?1:0;
        }
        QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f); zc_memo_ms=1e3*double(t1.QuadPart-t0.QuadPart)/double(f.QuadPart);
    }
    if(group_draws && !zc_ab_off && !by_piece) {
        const auto split=std::stable_partition(opaque.begin(),opaque.end(),[](const Draw &d){return !d.asset->surfaces[d.surface].blend;});
        const auto order=[](const Draw &a,const Draw &b){
            if(a.asset!=b.asset) return std::less<const void *>()(a.asset,b.asset);
            if(a.surface!=b.surface) return a.surface<b.surface;
            if(a.pose!=b.pose) return a.pose<b.pose;
            if(a.object->alpha_mode!=b.object->alpha_mode) return a.object->alpha_mode<b.object->alpha_mode;
            if(a.object->reverse_cull!=b.object->reverse_cull) return a.object->reverse_cull<b.object->reverse_cull;
            return a.distance<b.distance;
        };
        std::sort(opaque.begin(),split,order);
    }
    if(motion_) motion_->cut_sampler=base_sampler(false,target.mip_bias);   // the cut-out covers the same pixels
    last_surfaces_=unsigned(opaque.size()+hidden_draws);
#ifdef XI12_SCENE_DEBUG
    if(trace_) fprintf(trace_,"owned view %u target %ux%u shift %.6g %.6g bias %.6g\n",target.view_id,target.width,target.height,
        target.jitter[0],target.jitter[1],target.mip_bias);   // what this call's draws take
#endif
    if(report) log("native: scenery owned color epoch=%llu selected_surfaces=%zu target=%ux%u",scene.epoch,opaque.size()+hidden_draws,target.width,target.height);
    // Material maps on our own light's pieces (the bump pieces' in place of the game's own): the maps the reader thread
    // has read are put on the GPU here, before the pass sets its state (a large upload may submit the list), once a frame
    // and as far as the frame's budget goes, and new ones asked of it; a piece whose maps wait draws without them until
    // they are there. With the maps off too, so those no frame needs are let go.
    const bool maps=sun_own_ && (material_strength_>0 || material_check_) && materials_.ready();
    if(sun_own_ && material_labels_ && (!material_grids_.res || material_grids_.any_dirty))
        prepare_material_grids(material_grids_,device_);
    const bool grids=material_grids_.srv!=UINT_MAX && !material_grids_.any_dirty;
    const auto mappable=[](const SceneObject &o,const ScenerySurface &s) { return s.texture && o.alpha_mode!=1; };
    if(materials_.ready()) materials_.begin(*r_,maps);
    if(maps) {
        D3D12_CPU_DESCRIPTOR_HANDLE views[2];
        unsigned bump=0,cut=0,plain=0;
        for(const auto &d:selected) {   // (the hidden ones too: their maps are kept)
            const auto &s=d.asset->surfaces[d.surface];
            bump+=s.bump; cut+=d.object->alpha_mode==1; plain+=!s.texture;
            if(mappable(*d.object,s)) materials_.prepare(*r_,static_cast<Texture8 *>(s.texture.Get())->img,views,true,s.texture_identity);
        }
        materials_.census(unsigned(selected.size()),bump,cut,plain);
        if(materials_.spent()) r_->reserve_upload(32ull<<20);
    }
    // The zone's water (with our own light, where the zone has a water map): its map as a texture, made anew when the
    // zone's changes (before the pass's state is set: a large upload may end the command list).
    // Our own water's: two 32 bits a unit square (the level's bits, and the upper water's or, off the water, the shore's). The game's sea sheets': the
    // height over each 4 units' square, and how much of the sheet shows there (WaterSheets).
    if(target.view_id==0) {   // (local zonecull: occlusion culling, see ZcHiz)
        auto &h=zc_hiz; ++h.frames; h.draws+=opaque.size()+hidden_draws;
        if(zc_cull_now) {
            LARGE_INTEGER t0,t1,f; QueryPerformanceCounter(&t0);
            ++h.culling_frames; const SceneObject *last=nullptr; const SceneryAsset *last_asset=nullptr; bool hidden=false;
            const auto before=opaque.size()+hidden_draws;
            if(!by_piece || !zc_memo) opaque.erase(std::remove_if(opaque.begin(),opaque.end(),[&](const Draw &d) {
                if(zc_memo) return d.zc_hide!=0;   // (local zonecull p2: worked out above)
                if(d.object!=last || d.asset!=last_asset) { last=d.object; last_asset=d.asset; hidden=zc_hiz_hidden(*d.object,d.asset->bounds); ++h.tests; if(hidden && zc_audit.want) zc_audit.culled.emplace_back(d.object,d.asset); }
                return hidden;
            }),opaque.end());
            h.culled+=before-opaque.size();
            if(h.mode==2) { ++h.moving_frames; h.moving_draws+=before; h.moving_culled+=before-opaque.size(); h.moving_t+=h.t; }
            QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f); h.test_ms+=zc_memo_ms+1e3*double(t1.QuadPart-t0.QuadPart)/double(f.QuadPart);
        }
        if(h.frames>=600 && zc_summary_due(0)) {   // (local zonecull n1: a summary at most every 5 minutes)
            log("zonecull: occlusion frames=%llu culling=%llu (%.0f%%) draws/frame %.0f culled/frame %.1f (%.1f%% of all draws) tests/culling frame %.0f test ms/culling frame %.3f",
                h.frames,h.culling_frames,100.0*h.culling_frames/double(h.frames),double(h.draws)/h.frames,double(h.culled)/h.frames,
                h.draws?100.0*h.culled/double(h.draws):0.0,h.culling_frames?double(h.tests)/h.culling_frames:0.0,h.culling_frames?h.test_ms/h.culling_frames:0.0);
            log("zonecull: occlusion moving frames=%llu (%.0f%%) draws/moving frame %.0f culled/moving frame %.1f (%.1f%%) mean travel %.3f",
                h.moving_frames,100.0*h.moving_frames/double(h.frames),h.moving_frames?double(h.moving_draws)/h.moving_frames:0.0,
                h.moving_frames?double(h.moving_culled)/h.moving_frames:0.0,h.moving_draws?100.0*h.moving_culled/double(h.moving_draws):0.0,h.moving_frames?h.moving_t/h.moving_frames:0.0);
            log("zonecull: moving tests outside=%llu tiles=%llu near=%llu unsettled=%llu culled=%llu; p11 %.3f p22 %.3f p33 %.7f p34 %.3f p43 %.5f; last d %.3f (zn %.7f) need %.1f px",
                h.why[0],h.why[1],h.why[2],h.why[3],h.why[4],h.p11,h.p22,h.p33,h.p34,h.p43,h.sample_d,h.sample_zn,h.sample_need);
            h.frames=h.culling_frames=h.draws=h.culled=h.tests=0; h.test_ms=0; h.moving_frames=h.moving_draws=h.moving_culled=0; h.moving_t=0; for(auto &w:h.why) w=0;
        }
    }
    const WaterMap &map=scene.water_map; const WaterSheets &sheets=scene.water_sheets;
    // Textures of a map that is gone go too: a zone without water and Lighting Off never ask for another, and kept the last
    // sea's. By the map alone, not by what this pass draws: in the headset a view without our light comes before the eyes.
    if(map.empty() || water_tex_.generation!=scene.water_generation) { map_release(water_tex_); map_release(inside_tex_); }
    if(map.empty() || sheets_tex_.generation!=scene.water_sheets_generation) map_release(sheets_tex_);
    const bool wet=sun_own_ && water_on_ && !map.empty() && map_upload(water_tex_,scene.water_generation,map.width,map.height,DXGI_FORMAT_R32G32_UINT,[&](uint32_t *row,UINT y) {
        for(size_t x=0,i=size_t(y)*map.width;x<size_t(map.width);++x,++i) {
            memcpy(row+2*x,&map.level[i],4);
            row[2*x+1]=map.level[i]!=WaterMap::kNone ? (map.upper.empty() ? 0 : map.upper[i]) : water_shore_packed(map,i);
        }
    });
    const bool seas=wet && !sheets.empty() && map_upload(sheets_tex_,scene.water_sheets_generation,sheets.width,sheets.height,DXGI_FORMAT_R32G32_FLOAT,[&](uint32_t *row,UINT y) {
        for(size_t x=0,i=size_t(y)*sheets.width;x<size_t(sheets.width);++x,++i) memcpy(row+2*x,&sheets.level[i],4),memcpy(row+2*x+1,&sheets.share[i],4);
    });
    const bool inside=wet && map.inside.size()==map.level.size() && map_upload(inside_tex_,scene.water_generation,map.width,map.height,DXGI_FORMAT_R8_UNORM,[&](uint32_t *row,UINT y) {
        memcpy(row,&map.inside[size_t(y)*map.width],size_t(map.width));
    });
    p.report=report; p.complete=complete; p.maps=maps; p.grids=grids; p.wet=wet; p.seas=seas; p.inside=inside;
    // (local zonecull w2a) The textures' uploads and state changes for the whole pass here, before its state is set: the
    // draw loop (record_pass) only reads them, so that it can run on the scenery worker. And each draw's lamp glass bit.
    p.prepassed=!zc_w2a_off;
    p.premapped=p.prepassed && !zc_w2d_off;   // (local zonecull w2d)
    for(auto &d:opaque) {
        const auto &s=d.asset->surfaces[d.surface];
        d.glass=lamp_glass_marks(scene.lamp_glass(*d.object,*d.asset),d.surface)?1:0;
        if(!p.prepassed) continue;
        for(auto *t:{s.texture.Get(),s.normal_map.Get()}) if(t) {
            auto &image=static_cast<Texture8 *>(t)->img;
            if(!image.res || image.srv==UINT_MAX) { ++p.missing_textures; continue; }
            image.upload_dirty(device_); r_->transition(image.res,image.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        if(!p.premapped) continue;
        // (local zonecull w2d) The draw's material maps and finish-grid tile, as the draw loop would look them up (after
        // the texture's upload above): they read the texture's picture and its keys, which the game may write anew while
        // the worker records.
        const SceneObject &o=*d.object; const bool rigid=o.family==SceneFamily::Transport,cut=o.alpha_mode==1 && s.texture;
        bool mapped=false; d.mat=0; d.tile=0;
        if(maps && mappable(o,s)) {
            auto &image=static_cast<Texture8 *>(s.texture.Get())->img;
            mapped=materials_.prepare(*r_,image,d.map_views,false,s.texture_identity);
            d.mat=mapped ? 1 : image.material_state==1 ? 2 : 0;
        }
        const bool labels=material_labels_ && (mappable(o,s) || cut) && !(s.blend && rigid) && !s.water && !s.water_sheet;
        const bool pack_finish=mapped && material_strength_>0 && materials_.roughness();
        if(labels && !pack_finish && grids) d.tile=int16_t(material_grid_tile(static_cast<Texture8 *>(s.texture.Get())->img));
    }
    // ... and the two sampler tables (wrap, and clamp for alpha mode 2), before anything is bound: a full sampler heap starts over
    // on a new list. (The first again: where the second has filled the heap, the first one's place is another's.)
    for(const int clamp:{0,1,0}) {
        D3D12_SAMPLER_DESC samplers[2]{samplers_[0],samplers_[1]};
        for(auto &sampler:samplers) {
            if(!sampler.MaxAnisotropy) { sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR; sampler.MaxLOD=FLT_MAX; sampler.MaxAnisotropy=1; sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER; }
            add_mip_bias(sampler,target.mip_bias);   // world texture sharpness, main view only
            add_aniso(sampler,aniso_);
        }
        samplers[0].AddressU=samplers[0].AddressV=clamp?D3D12_TEXTURE_ADDRESS_MODE_CLAMP:D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        p.samplers[clamp]=r_->gpu_sampler_table(samplers,2);
    }
    (void)view;
    return true;
}
void SceneryRenderer::fog_scan(const SceneRegistry &scene) {
    const SceneryInputs *last=nullptr; uint8_t index=0;
    for(auto &d:sorted_) {
        const auto &o=*d.object; d.fog=0;
        if(!o.area_input || !o.area_input->ready) continue;   // (record_pass leaves it out)
        const auto &environment=*o.area_input;
        if(&environment==last) { d.fog=index; continue; }
        last=&environment;
        fog_colour_=environment.fog_color;
        // Path tracing's fog: this piece's fog colour among the frame's first three (0: fog off, or a fourth colour).
        if(fog_frame_!=r_->frame) { fog_frame_=r_->frame; fog_count_=0; memset(widest_fog_,0,sizeof widest_fog_); }
        const DWORD rgb=environment.fog_color&0xFFFFFF; unsigned fog_index=0;
        if(fog_enabled_) {
            for(unsigned i=0;i<fog_count_ && !fog_index;++i) if(fog_table_[i]==rgb) fog_index=i+1;
            if(!fog_index && fog_count_<3) { fog_table_[fog_count_]=rgb; fog_index=++fog_count_; }
        }
        d.fog=index=uint8_t(fog_index);
        fog_end_=environment.fog_end; fog_seen_ok_=fog_enabled_;
        float fog_start=environment.fog_start,fog_end=environment.fog_end;
        if(!scene.far_fog && fog_end>0 && scene.far_distance>fog_end) {   // (as record_pass)
            const float k=scene.far_distance/fog_end; fog_start*=k; fog_end*=k;
        }
        const float widest=fog_enabled_?(std::max)(fog_end,scene.far_distance):0.f;
        if(widest>widest_fog_[2]) { widest_fog_[0]=fog_start; widest_fog_[1]=fog_end; widest_fog_[2]=widest; memcpy(&widest_fog_[3],&rgb,4); }
    }
}
// (local zonecull wx19) part, from, to: the job's part (0 or 1) and its draws of sorted_; both parts may run at once.
bool SceneryRenderer::record_pass(const SceneRegistry &scene,const SceneryTarget &target,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,const ZoneLight *light,const XMFLOAT4X4 &view,const PassState &p,ZcRec *rec,unsigned part,size_t from,size_t to) {
    auto &opaque=sorted_; bool complete=p.complete;
    to=(std::min)(to,opaque.size());
    if(!rec) fog_scan(scene);
    PsoMemo psos; unsigned cut_draws=0; float cut_nearest=FLT_MAX; XMFLOAT3 cut_at{};
    const bool maps=p.maps,grids=p.grids,wet=p.wet,seas=p.seas,inside=p.inside;
    const auto mappable=[](const SceneObject &o,const ScenerySurface &s) { return s.texture && o.alpha_mode!=1; };
    const WaterSheets &sheets=scene.water_sheets;
    // (local zonecull w2) rec: on the scenery worker, into its own list, upload ring and views; its motion records apart
    MotionSink *const mo=rec ? job_motion_ : motion_;
    const auto up=[&](UINT64 size,UINT64 align) { return rec ? r_->zc_rec_upload(*rec,size,align) : r_->upload(size,align); };
    if(!rec) r_->ensure_open();
    ID3D12GraphicsCommandList *const cl=rec ? rec->list : r_->list;
    (void)eye;
    if(sun_) { const D3D12_CPU_DESCRIPTOR_HANDLE targets[6]{target.rtv,sun_rtv_[0],sun_rtv_[1],sun_rtv_[2],sun_rtv_[3],sun_paint_rtv_}; cl->OMSetRenderTargets(sun_paint_?6:sun_lamps_?5:sun_own_?4:3,targets,FALSE,&target.dsv); }
    else cl->OMSetRenderTargets(1,&target.rtv,FALSE,&target.dsv);
    // Our own sun light, once for the pass: toward the zone's light in view space (the direction the helper's ray takes),
    // and the view's handedness (with each piece's own, the tangent frame's).
    XMFLOAT3 own_light{}; const bool own_view_mirrored=XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&view)))<0;
    if(sun_own_ && light) {
        const XMVECTOR travels=sun_ray_set_ ? XMVectorSet(sun_ray_[0],sun_ray_[1],sun_ray_[2],0) : XMVectorSet(light->light.Direction.x,light->light.Direction.y,light->light.Direction.z,0);
        XMStoreFloat3(&own_light,-XMVector3Normalize(XMVector3TransformNormal(travels,XMLoadFloat4x4(&view))));
    }
    const D3D12_VIEWPORT viewport{0,0,float(target.width),float(target.height),0,1}; const D3D12_RECT scissor{0,0,LONG(target.width),LONG(target.height)};
    cl->RSSetViewports(1,&viewport); cl->RSSetScissorRects(1,&scissor);
    cl->SetGraphicsRootSignature(root_.Get()); cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    // Bounce light: the meters' two pictures for the pass (empty views without it), and what each draw reads them by.
    const bool bounce=bounce_on_ && bounce_.pictures[0].ptr && bounce_.pictures[1].ptr;
    {
        const D3D12_CPU_DESCRIPTOR_HANDLE pictures[5]{bounce ? bounce_.pictures[0] : r_->null_srv_2d,bounce ? bounce_.pictures[1] : r_->null_srv_2d,
            wet ? r_->srv_cpu.at(water_tex_.srv) : r_->null_srv_2d,seas ? r_->srv_cpu.at(sheets_tex_.srv) : r_->null_srv_2d,
            inside ? r_->srv_cpu.at(inside_tex_.srv) : r_->null_srv_2d};   // ... and our own water's maps
        cl->SetGraphicsRootDescriptorTable(bounce_parameter_,(rec ? r_->zc_rec_srv_table(*rec,pictures,5) : r_->gpu_srv_table(pictures,5)));
    }
    XMFLOAT4X4 view_to_world{}; XMStoreFloat4x4(&view_to_world,XMMatrixInverse(nullptr,XMLoadFloat4x4(&view)));
    // Descriptor tables and the pipeline are set only when they differ from the previous draw.
    ID3D12PipelineState *bound_pso=nullptr;
    SIZE_T bound_textures[4]{SIZE_MAX,SIZE_MAX,SIZE_MAX,SIZE_MAX}; int bound_sampler=-1;
    D3D12_GPU_DESCRIPTOR_HANDLE sampler_tables[2]{}; bool sampler_ready[2]{};
    unsigned zc_draws=0,zc_pso=0,zc_tables=0,zc_objects=0,zc_motion=0,zc_layers=0,zc_ia=0; const SceneObject *zc_last=nullptr;   // (local zonecull stats)
    // (local zonecull change) The input streams are set only when they differ from the previous draw's.
    D3D12_VERTEX_BUFFER_VIEW bound_streams[2]{}; D3D12_INDEX_BUFFER_VIEW bound_index{}; bool streams_bound=false;
    const bool zc_stream=!zc_ab_off && !(zc_p2_off&4);   // (local zonecull p2)
    const auto list=r_->epoch;   // (read on the game thread alone: the worker has a list and a ring of its own)
    for(size_t at=from;at<to;++at) {
        const auto &draw=opaque[at];
        const auto &o=*draw.object; const auto &s=draw.asset->surfaces[draw.surface]; const auto &b=*draw.buffer;
        if(&o!=zc_last) { ++zc_objects; zc_last=&o; }
        const XMFLOAT4X4 stands=blown_world(o);   // (local zonecull weather: a plant as the wind bends it)
        const auto world=XMLoadFloat4x4(&stands); XMVECTOR determinant; const auto inverse=XMMatrixInverse(&determinant,world);
        const bool rigid=o.family==SceneFamily::Transport;
        // The transport drawer sets the opaque bias once for all its parts (discover_rigid_model).
        const auto bias=*reinterpret_cast<const DWORD *>(scene.scenery_layout.bias[!rigid && s.blend?1:0]) & 31;
        auto *pso=state(target.color,target.depth,s,o.reverse_cull,bias,rigid,o.alpha_mode!=1,false,&psos); if(!pso) {complete=false;continue;}
        D3D12_CPU_DESCRIPTOR_HANDLE textures[4]{r_->null_srv_2d,r_->null_srv_2d,r_->null_srv_2d,r_->null_srv_2d};
        bool ready=true; unsigned slot=0;
        for(auto *t:{s.texture.Get(),s.normal_map.Get()}) {
            if(t) {
                auto &image=static_cast<Texture8 *>(t)->img;
                if(!image.res || image.srv==UINT_MAX) {ready=false;break;}
                if(!p.prepassed) { image.upload_dirty(device_); r_->transition(image.res,image.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE); }
                textures[slot]=r_->srv_cpu.at(image.srv);
            }
            ++slot;
        }
        if(!ready) {complete=false;continue;}
        // (its maps as read above; none is read here, mid-pass)
        D3D12_CPU_DESCRIPTOR_HANDLE map_views[2]{draw.map_views[0],draw.map_views[1]};   // (local zonecull w2d: premapped)
        const bool mapped=p.premapped ? draw.mat==1 :
            maps && mappable(o,s) && materials_.prepare(*r_,static_cast<Texture8 *>(s.texture.Get())->img,map_views,false,s.texture_identity);
        if(mapped) { textures[2]=map_views[0]; textures[3]=map_views[1]; }
        Constants c{}; XMStoreFloat4x4(&c.clip,world*XMLoadFloat4x4(&vp)); XMStoreFloat4x4(&c.normal,XMMatrixTranspose(inverse));
        // (the check: 1 green, maps; 2 red, the pack has none for this texture; 0 not looked up)
        const float check=!material_check_ || !maps || !mappable(o,s) ? 0.f : mapped ? 1.f :
                          (p.premapped ? draw.mat==2 : static_cast<Texture8 *>(s.texture.Get())->img.material_state==1) ? 2.f : 0.f;
        // (a cut-out's too: ps_sun_cut marks its metal, by its label or by its grid where the grid has metal)
        const bool cut=o.alpha_mode==1 && s.texture;
        const bool labels=material_labels_ && (mappable(o,s) || cut) && !(s.blend && rigid) && !s.water && !s.water_sheet;
        // In the class view 3 means unassigned, 4 and up select the class colour.
        // A contributing pack retains its roughness and its existing green check; the label still gives the kind. One
        // whose pack.ini says it has no roughness gives its normals alone (maps.x below 0): the finish stays ours, as at 0 %.
        const bool pack=mapped && material_strength_>0,pack_finish=pack && materials_.roughness();
        int tile=0;
        if(p.premapped) tile=draw.tile;
        else if(labels && !pack_finish && grids)
            tile=material_grid_tile(static_cast<Texture8 *>(s.texture.Get())->img);
        if(cut && !material_grid_has_metal(tile)) tile=0;
        if(tile) textures[3]=r_->srv_cpu.at(material_grids_.srv);
        c.maps={mapped ? (materials_.roughness() ? material_strength_ : -material_strength_) : 0.f,material_check_ && labels && !pack && !cut ? 3.f+s.label.kind : check,
                labels ? float(s.label.roughness+256u*s.label.kind) : 0.f,float(o.alpha_mode==2 ? -tile : tile)};
        if(!o.area_input || !o.area_input->ready) {complete=false;continue;}
        const auto &environment=*o.area_input;
        XMStoreFloat4x4(&c.view,world*XMLoadFloat4x4(&view));
        const auto &primary=s.bump?environment.shader_directional:environment.directional[0];
        c.direction={primary.Direction.x,primary.Direction.y,primary.Direction.z,0};
        c.diffuse={primary.Diffuse.r,primary.Diffuse.g,primary.Diffuse.b,0};
        if(s.bump) { XMStoreFloat4(&c.direction,XMVector3TransformNormal(-XMLoadFloat4(&c.direction),inverse)); c.ambient=environment.shader_ambient; }
        else {
            XMStoreFloat4x4(&c.normal,XMMatrixTranspose(XMMatrixInverse(nullptr,world*XMLoadFloat4x4(&view))));
            XMStoreFloat4(&c.direction,XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat4(&c.direction),XMLoadFloat4x4(&view))));
            c.ambient=unpack_color(environment.ambient); if(environment.light_count>1) {
            const auto &second=environment.directional[1]; c.direction2={second.Direction.x,second.Direction.y,second.Direction.z,0};
            XMStoreFloat4(&c.direction2,XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat4(&c.direction2),XMLoadFloat4x4(&view))));
            c.diffuse2={second.Diffuse.r,second.Diffuse.g,second.Diffuse.b,0};
        }}
        const unsigned fog_index=draw.fog;   // (local zonecull wx19: fog_scan)
        c.fog_color=unpack_color(environment.fog_color);
        float fog_start=environment.fog_start,fog_end=environment.fog_end;
        if(!scene.far_fog && fog_end>0 && scene.far_distance>fog_end) {   // (Distant Fog off: the whole fog stretched to Draw Distance)
            const float k=scene.far_distance/fog_end; fog_start*=k; fog_end*=k;
        }
        c.fog_params={fog_start,fog_end,fog_enabled_?(std::max)(fog_end,scene.far_distance):0.f,o.normalize_normals?1.f:0.f};
        const bool eye=target.view_id==1 || target.view_id==2 || independent_view_;
        const auto &lights=eye?o.eye_local_lights:o.local_lights;
        // (The game's own light off, or made ours: none of its lights. And lamps and torches as our own lights: none of
        // the game's on a piece that writes the lamp surface; the helper lights it.)
        // The frame's lamps only (sun_lamp_points): another light of the piece's (a lamp beyond the nearest sent, a
        // ship's or a piece of furniture's own lamp) stays the game's. A cut-out leaves them out with `sun_lamps_marked_`.
        const bool own_lamps=sun_lamps_ && !s.blend && (o.alpha_mode!=1 || sun_lamps_marked_);   // (an eye too, in VR's look)
        auto light_count=game_light_off_ ? 0u : eye?o.eye_local_light_count:o.local_light_count;
        std::array<D3DLIGHT8,4> kept;
        auto fade=o.eye_local_fade;   // (each kept light's own fade moves down with it)
        if(own_lamps && light_count) {
            unsigned n=0;
            for(unsigned i=0;i<light_count;++i) {
                const bool ours_now=lights[i].Type==D3DLIGHT_POINT && lamp_points_ &&
                    lamp_points_->contains(lights[i].Position.x,lights[i].Position.y,lights[i].Position.z);
                if(!ours_now) { fade[n]=fade[i]; kept[n++]=lights[i]; }
            }
            if(o.alpha_mode==1 && n<light_count) {   // a tree or a fence in our own lamp light (take_cut_lamps)
                ++cut_draws;
                const DirectX::XMFLOAT3 &nearest_lamp=lamp_points_->first();
                const float dx=o.origin.x-nearest_lamp.x,dy=o.origin.y-nearest_lamp.y,dz=o.origin.z-nearest_lamp.z,d=dx*dx+dy*dy+dz*dz;
                if(d<cut_nearest) { cut_nearest=d; cut_at=o.origin; }
            }
            light_count=n;
        }
        c.material={s.bump?1.f:0.f,o.alpha_mode==1?1.f:0.f,s.texture?1.f:0.f,float(light_count)};
        XMVECTOR eye_position{};
        if(eye) eye_position=XMMatrixInverse(nullptr,XMLoadFloat4x4(&view)).r[3];
        for(unsigned i=0;i<light_count;++i) {
            D3DLIGHT8 light=own_lamps ? kept[i] : lights[i]; auto &point=c.points[i];
            // A lamp whose program fades it by camera distance: in an eye, the game's rule from this eye's own position.
            if(eye && fade[i].y>0 && light.Type==D3DLIGHT_POINT) {
                const float d=XMVectorGetX(XMVector3Length(XMVectorSet(light.Position.x,light.Position.y,light.Position.z,0)-eye_position));
                const float f=LampRegistry::camera_fade(d,fade[i].x,fade[i].y);
                if(f<=0) { light.Diffuse={}; light.Theta=0; light.Attenuation2=1; }
                else if(f<1) { light.Theta*=f; light.Attenuation2/=f; }
            }
            if(!s.bump && light.Type==D3DLIGHT_DIRECTIONAL) {
                XMStoreFloat4(&point.position,XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(light.Direction.x,light.Direction.y,light.Direction.z,0),XMLoadFloat4x4(&view))));
                point.position.w=-1;
            } else {
                XMStoreFloat4(&point.position,XMVector3TransformCoord(XMVectorSet(light.Position.x,light.Position.y,light.Position.z,1),s.bump?inverse:XMLoadFloat4x4(&view)));
                point.position.w=light.Range*light.Range;
            }
            // The packed program uses the source +0x60 (Theta) as power.
            // Fixed function instead uses the reciprocal-power Attenuation2.
            point.diffuse={light.Diffuse.r,light.Diffuse.g,light.Diffuse.b,light.Theta};
            point.attenuation={light.Attenuation0,light.Attenuation1,light.Attenuation2,0};
            point.ambient={light.Ambient.r,light.Ambient.g,light.Ambient.b,0};
        }
        c.half_pixel={(1.f+2*target.jitter[0])/target.width,-(1.f+2*target.jitter[1])/target.height,0,0};   // + Stage 3's shift
        if(sun_) c.half_pixel.z=-float(bias)*(target.depth==DXGI_FORMAT_D16_UNORM ? 1.f/65535 : 1.f/16777216);   // its depth bias
        // A cut-out's own pixels: its sun depth negated (ps_sun), while trees and fences cast, and always with our own light
        // (whose ordinary pixels the helper traces from the surface picture, which a cut-out does not write).
        if((sun_cutouts_ || sun_own_) && o.alpha_mode==1) c.half_pixel.w=1;
        if(sun_ && light) {   // the ray-traced sun: which light this piece receives, split from the rest (the helper traces it)
            const auto zone=[&](const D3DLIGHT8 &l){return l.Direction.x==light->light.Direction.x && l.Direction.y==light->light.Direction.y && l.Direction.z==light->light.Direction.z;};
            c.shadow_flags={0, (!s.blend || !rigid) && (!s.bump || !o.area || sun_areas_) ? 1.f : 0.f, sun_areas_ || zone(environment.directional[0])?1.f:0.f,environment.light_count>1 && zone(environment.directional[1])?1.f:0.f};
            if(true || night_ambient_<1.f || night_moon_<1.f || sun_tint_[0]!=1.f || sun_tint_[1]!=1.f || sun_tint_[2]!=1.f ||
               sky_tint_[0]!=1.f || sky_tint_[1]!=1.f || sky_tint_[2]!=1.f) {   // darker nights and the living sky's colours: the ambient and the zone's sun or moon, not lamps
                c.ambient.x*=night_ambient_*sky_tint_[0]; c.ambient.y*=night_ambient_*sky_tint_[1]; c.ambient.z*=night_ambient_*sky_tint_[2];
                if(c.shadow_flags.z>.5f) { c.diffuse.x*=night_moon_*sun_tint_[0]; c.diffuse.y*=night_moon_*sun_tint_[1]; c.diffuse.z*=night_moon_*sun_tint_[2]; }
                if(c.shadow_flags.w>.5f) { c.diffuse2.x*=night_moon_*sun_tint_[0]; c.diffuse2.y*=night_moon_*sun_tint_[1]; c.diffuse2.z*=night_moon_*sun_tint_[2]; }
            }
            if(sun_fixed_) {   // a cave's or indoor zone's fixed light, kept as the game draws it (sun_fixed_kept_)
                c.shadow_flags.y=0;
                if(sun_fixed_light_!=1.f) {   // ... at Cave Brightness: its ambient and its own light
                    const float k=sun_fixed_light_<0.f ? 0.f : sun_fixed_light_;
                    c.ambient.x*=k; c.ambient.y*=k; c.ambient.z*=k;
                    if(c.shadow_flags.z>.5f) { c.diffuse.x*=k; c.diffuse.y*=k; c.diffuse.z*=k; }
                    if(c.shadow_flags.w>.5f) { c.diffuse2.x*=k; c.diffuse2.y*=k; c.diffuse2.z*=k; }
                }
            }
            if(sun_own_) {   // the light, the frame's handedness (the piece's and the view's), the view and the rock mode
                const bool mirrored=(XMVectorGetX(determinant)<0)!=own_view_mirrored;
                c.own={own_light.x,own_light.y,own_light.z,mirrored?-1.f:1.f};
                // under path tracing (relief) the share is our light whole, not what of it fits under white
                c.own_view={sun_only_ || (bounce_on_ && bounce_.relief)?1.f:0.f,sun_flat_?1.f:0.f,paint_out_,0};
                // The tuning tab's shadow darkness: light moved between the ambient and the zone's light this piece
                // receives (as ps_sun_own's `receives`), so its shade gets darker or lighter and a face toward the light
                // keeps its brightness.
                float *zone_light=c.shadow_flags.y<.5f ? nullptr : c.shadow_flags.z>.5f ? &c.diffuse.x : !s.bump && c.shadow_flags.w>.5f ? &c.diffuse2.x : nullptr;
                // The zone's light as we shade with it (sun_shape): faded at the horizon, and toward our ray where the
                // path's shape moves it (the piece's own rounded light then follows the ray the helper traces).
                const XMVECTOR travels=sun_ray_set_ ? XMVectorSet(sun_ray_[0],sun_ray_[1],sun_ray_[2],0) : XMVectorSet(light->light.Direction.x,light->light.Direction.y,light->light.Direction.z,0);
                if(zone_light) {
                    zone_light[0]*=sun_fade_; zone_light[1]*=sun_fade_; zone_light[2]*=sun_fade_;
                    if(sun_ray_set_) {
                        XMFLOAT4 &direction=zone_light==&c.diffuse.x ? c.direction : c.direction2;
                        if(s.bump) XMStoreFloat4(&direction,XMVector3TransformNormal(-travels,inverse));
                        else XMStoreFloat4(&direction,XMVector3Normalize(XMVector3TransformNormal(travels,XMLoadFloat4x4(&view))));
                    }
                }
                if(sun_darkness_ && zone_light) look_move_light(&c.ambient.x,zone_light,sun_darkness_);
                // Our light on everything: a piece that does not receive the zone's light as its own (a named area's:
                // in the zones looked at, the covered and indoor-lit ones) keeps its light and adds our sun or moon, for
                // the ray to keep or remove. Not a transport's blended layers (they only thin the share below).
                const bool receives=c.shadow_flags.y>.5f && (c.shadow_flags.z>.5f || (!s.bump && c.shadow_flags.w>.5f));
                if(sun_all_ && !receives && !(s.blend && rigid)) {
                    c.own_view.w=1;
                    c.own_color={light->light.Diffuse.r*sun_fade_*night_moon_*sun_tint_[0],light->light.Diffuse.g*sun_fade_*night_moon_*sun_tint_[1],light->light.Diffuse.b*sun_fade_*night_moon_*sun_tint_[2],0};
                    XMStoreFloat4(&c.own_local,XMVector3Normalize(XMVector3TransformNormal(-travels,inverse)));
                }
                c.own_color.w=sun_flat_ ? 0.f : rock_soft_;   // (after the block above, which sets the colour)
                // The game's own light off (the check, or made ours): only the zone light this piece receives stays (no
                // ambient, no other directional light; lamps went with light_count above).
                if(game_light_off_ && !(sun_areas_ && o.area)) {
                    c.ambient.x=c.ambient.y=c.ambient.z=0;
                    if(zone_light!=&c.diffuse.x) c.diffuse.x=c.diffuse.y=c.diffuse.z=0;
                    if(zone_light!=&c.diffuse2.x) c.diffuse2.x=c.diffuse2.y=c.diffuse2.z=0;
                }
            }
        }
        // Ambient Light: the least flat light, after darker nights, Cave Brightness and shadow darkness. Not where the
        // game's light is made ours (its ambient is off above; bounce light's least light carries it).
        if(ambient_floor_>0.f && !(game_light_off_ && !(sun_areas_ && o.area))) look_ambient_floor(&c.ambient.x,ambient_floor_);
#ifdef XI12_SCENE_DEBUG
        if(trace_) {
            fprintf(trace_,"owned placement %u asset %u surface %u kind %u bump %u blend %u bias %u fog %u normalize %u area %u tex %p normal %p lights %u\n",
                unsigned(o.producer),unsigned(draw.asset->source),draw.surface,draw.asset->kind,unsigned(s.bump),unsigned(s.blend),bias,unsigned(fog_enabled_),unsigned(o.normalize_normals),unsigned(o.area),s.texture.Get(),s.normal_map.Get(),o.local_light_count);
            const auto vector=[&](const char *name,const XMFLOAT4 &v){fprintf(trace_," %s(%.9g %.9g %.9g %.9g)",name,v.x,v.y,v.z,v.w);};
            vector("direction",c.direction); vector("diffuse",c.diffuse); vector("ambient",c.ambient); vector("direction2",c.direction2); vector("diffuse2",c.diffuse2);
            vector("fog_color",c.fog_color); vector("fog_params",c.fog_params); vector("material",c.material); vector("shadow_flags",c.shadow_flags); fputc('\n',trace_);
            fprintf(trace_," cull reverse=%u two_sided=%u\n",unsigned(o.reverse_cull),unsigned(s.two_sided));
            if(!s.vertices.empty()) {
                const auto &v=s.vertices.front();
                fprintf(trace_," vertex0 pos %.9g %.9g %.9g normal %.9g %.9g %.9g color %08x uv %.9g %.9g\n",
                    v.position.x,v.position.y,v.position.z,v.normal.x,v.normal.y,v.normal.z,v.color,v.uv.x,v.uv.y);
            }
            for(unsigned n=0;n<4;++n) { const auto &m=c.clip; fprintf(trace_," clip%u(%.9g %.9g %.9g %.9g)\n",n,m.m[0][n],m.m[1][n],m.m[2][n],m.m[3][n]); }
            for(unsigned n=0;n<o.local_light_count;++n) {vector("point_position",c.points[n].position); vector("point_diffuse",c.points[n].diffuse); vector("point_attenuation",c.points[n].attenuation); vector("point_ambient",c.points[n].ambient);fputc('\n',trace_);}
        }
#endif
        // (Under a fixed light with the game's sky, a named area's pieces keep the game's own fill: the sea floor's blue.)
        if(bounce && !(sun_areas_ && o.area)) {
            c.bounce={1,bounce_.strength,bounce_.floor,bounce_.alone?1.f:0.f}; c.view_to_world=view_to_world;
            c.least={bounce_.least[0],bounce_.least[1],bounce_.least[2],bounce_.least_sunlit};
            c.steady={bounce_.steady[0],bounce_.steady[1],bounce_.steady[2],bounce_.steady[3]};
            memcpy(c.bounce_grid,bounce_.grid,sizeof c.bounce_grid); c.bounce_middle=bounce_.middle;
            // Closed-in places, where our ray traces the zone's light (a cave's kept light has no piece receiving it).
            if(sun_own_ && !sun_fixed_ && bounce_.closed_edge>0) c.closed={bounce_.closed_edge,bounce_.closed_light,0,0};
            c.closed.w=bounce_.closed_view;
        }
        c.closed.z=float(fog_index+(draw.glass?4u:0u));
        // The zone's water (water_on): on our scenery that is not a cut-out (a tree's or a fence's foot under water follows
        // the painted colours' dial, as before). A solid piece's own colour carries its depth under the water, map or none
        // (0: dry). A ship's sea is left to the game's light either way. A picture of the water's surface, cut-out or not.
        if(sun_own_ && (o.alpha_mode!=1 || s.water_picture)) {
            c.water={0,0,0,water_on_ && !s.blend ? 1.f : 0.f};
            if(wet) {
                c.water.x=scene.water_map.origin_x; c.water.y=scene.water_map.origin_z; c.water.z=1;
                c.water_size={float(scene.water_map.width),float(scene.water_map.height),0,0}; c.view_to_world=view_to_world;
                if(seas) c.water_sheets={sheets.origin_x,sheets.origin_z,float(sheets.width),float(sheets.height)};
            }
            c.water_size.z=s.sea ? 1.f : s.water_picture ? 2.f : wet && water_past_marks_ ? 3.f : 0.f;
            c.water_size.w=bounce_on_ && bounce_.relief ? 1.f : 0.f;   // (relief_marked)
        }
        c.layer.y=strip_glare_; c.layer.z=strip_pearl_;
        const auto constants=up(sizeof c,256); if(!constants.cpu) {complete=false;continue;}
        if(zc_stream) zc_stream_copy(constants.cpu,&c,sizeof c); else memcpy(constants.cpu,&c,sizeof c);
        if(!rec) { r_->ensure_open(); if(r_->epoch!=list) return false; }   // (a full upload ring ended the list this pass was bound to)
        const int clamp=o.alpha_mode==2?1:0;
        if(!sampler_ready[clamp]) { sampler_tables[clamp]=p.samplers[clamp]; sampler_ready[clamp]=true; }   // (local zonecull w2: made by prepare_pass)
        if(pso!=bound_pso) {cl->SetPipelineState(pso); bound_pso=pso; ++zc_pso;}
        ++zc_draws;
        cl->SetGraphicsRootConstantBufferView(0,constants.gpu);
        if(textures[0].ptr!=bound_textures[0] || textures[1].ptr!=bound_textures[1] || textures[2].ptr!=bound_textures[2] || textures[3].ptr!=bound_textures[3]) {
            cl->SetGraphicsRootDescriptorTable(1,r_->gpu_srv_table_kept(textures,4,rec)); ++zc_tables;
            for(unsigned i=0;i<4;++i) bound_textures[i]=textures[i].ptr;
        }
        if(clamp!=bound_sampler) {cl->SetGraphicsRootDescriptorTable(2,sampler_tables[clamp]); bound_sampler=clamp;}
        if(draw.pose>=b.positions.size()) {complete=false;continue;}
        const D3D12_VERTEX_BUFFER_VIEW streams[]{b.positions[draw.pose],b.attributes};
        if(zc_ab_off || !streams_bound || memcmp(streams,bound_streams,sizeof streams)) { cl->IASetVertexBuffers(0,2,streams); memcpy(bound_streams,streams,sizeof streams); ++zc_ia; }
        if(zc_ab_off || !streams_bound || memcmp(&b.indices,&bound_index,sizeof bound_index)) { cl->IASetIndexBuffer(&b.indices); bound_index=b.indices; }
        streams_bound=true;
        cl->DrawIndexedInstanced(b.count,1,0,0,0);
        // A ground layer with a material of its own (a label, a finish grid or material maps) under our own light: again,
        // its surface alone (Constants::layer), so path tracing's shine takes the layer's material where the layer shows,
        // not the solid piece's under it. (A layer without one, and the sky's and the effects' layers, are left as before.)
        if(labels && !cut && s.blend && !rigid && sun_ && sun_own_ && (s.label.kind || s.label.roughness || tile || mapped)) {
            if(auto *surface_pso=state(target.color,target.depth,s,o.reverse_cull,bias,rigid,true,true,&psos)) {
                c.layer.x=float(r_->frame%65536);
                const auto again=up(sizeof c,256);
                if(!rec) { r_->ensure_open(); if(r_->epoch!=list) return false; }
                if(again.cpu) {
                    memcpy(again.cpu,&c,sizeof c);
                    if(surface_pso!=bound_pso) {cl->SetPipelineState(surface_pso); bound_pso=surface_pso;}
                    cl->SetGraphicsRootConstantBufferView(0,again.gpu);
                    cl->DrawIndexedInstanced(b.count,1,0,0,0); ++zc_layers;
                }
            }
        }
        // Surfaces that write depth; see-through ones (no depth) keep the motion of what is behind them.
        if(mo && (o.family==SceneFamily::Fixed || o.family==SceneFamily::Transport || o.moving || b.positions.size()>1) && (!s.blend || rigid))
        {
            if(rec) { std::lock_guard<std::mutex> lock(motion_lock_); record_motion(*mo,part ? *job_motion_draws2_ : *job_motion_draws_,o,draw,b,bias,textures[0]); }
            else record_motion(*mo,mo->draws,o,draw,b,bias,textures[0]);
            ++zc_motion;
        }
    }
    if(cut_draws) {
        std::lock_guard<std::mutex> lock(cut_lock_); cut_lamp_draws_+=cut_draws;
        if(cut_nearest<cut_lamp_nearest_) { cut_lamp_nearest_=cut_nearest; cut_lamp_at_=cut_at; }
    }
    if(zc_stream) _mm_sfence();   // (local zonecull p2: the streamed constants before the list is submitted)
    unsigned zc_unique=0,zc_uniqueobj=0;
    const bool zc_say=part==0 && target.view_id==0 && r_->frame%1000==0 && zc_summary_due(1);   // (local zonecull n1: at most every 5 minutes)
    if(zc_say) {   // (how many draws share an asset's surface: what instancing could merge)
        std::vector<std::pair<const void *,unsigned>> keys; std::vector<const void *> assets; keys.reserve(opaque.size());
        for(const auto &d:opaque) if(!d.asset->surfaces[d.surface].blend) { keys.push_back({d.asset,d.surface*256+d.pose}); assets.push_back(d.asset); }
        std::sort(keys.begin(),keys.end()); zc_unique=unsigned(std::unique(keys.begin(),keys.end())-keys.begin());
        std::sort(assets.begin(),assets.end()); zc_uniqueobj=unsigned(std::unique(assets.begin(),assets.end())-assets.begin());
        log("zonecull: scenery unique opaque surfaces %u (of %zu non-blend draws), unique assets %u",zc_unique,keys.size(),zc_uniqueobj);
    }
    if(zc_say)
        log("zonecull: scenery frame %llu draws %u objects %u pso %u tables %u streams %u layers %u motion %u kept %llu/%llu",(unsigned long long)r_->frame,zc_draws,zc_objects,zc_pso,zc_tables,zc_ia,zc_layers,zc_motion,
            (unsigned long long)r_->stats_kept_hits,(unsigned long long)r_->stats_kept_misses);
    if(sun_) cl->OMSetRenderTargets(1,&target.rtv,FALSE,&target.dsv);   // the sun's two targets go with our scenery
    return complete;
}
// ---- (local zonecull w2) the scenery worker -------------------------------------------------------------------------
// One job a frame: the main view's draw recording (record_pass) and the occlusion reduction after it, on the worker's
// own list, which the next submission runs between the list closed at the job's start and the one opened after it, so
// the GPU sees the same order as before. The game thread goes on with the game's draws meanwhile.
bool SceneryRenderer::post_job(const SceneRegistry &scene,const SceneryTarget &target,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,
                               const ZoneLight *light,const XMFLOAT4X4 &view,const PassState &p,Image &depth,bool cull,double a_ms) {
    if(job_out_ || !r_->zc_idle() || !r_->zc_rec_init(rec_)) return false;
    if(!job_motion_draws_) job_motion_draws_=new std::vector<MotionDraw>();
    // (local zonecull wx19) Many draws: the second half goes to a second worker. (Fewer are done before the game thread asks.)
    static const bool may_split=cfg_int("native.scene_split",1)!=0;
    bool split=may_split && !(zc_p2_off&8192) && sorted_.size()>=600 && r_->zc_rec_init(rec2_,1);
    if(split && !job_motion_draws2_) job_motion_draws2_=new std::vector<MotionDraw>();
    if(split && !job_thread2_) {
        job_thread2_=CreateThread(nullptr,0,job_main2,this,0,nullptr);
        if(job_thread2_) log("zonecull: wx19 second scenery worker started"); else split=false;
    }
    if(!job_thread_) {
        job_thread_=CreateThread(nullptr,0,job_main,this,0,nullptr);
        if(!job_thread_) return false;
        log("zonecull: w2 scenery worker started");
    }
    const bool hiz=cull && zc_hiz_build(*r_);   // (made here, on the game thread)
    auto &j=job_;
    j.scene=&scene; j.target=target; j.vp=vp; j.view=view; j.eye=eye; j.has_light=light!=nullptr; if(light) j.light=*light;
    j.p=p; j.depth=&depth; j.depth_state=depth.state; j.cull=hiz; j.epoch=scene.epoch; j.begun=j.complete=j.begun2=j.complete2=false; j.ms=0; j.a_ms=a_ms;
    j.split=split; j.mid=split ? sorted_.size()/2 : SIZE_MAX; job_left_=split ? 2 : 1;
    job_motion_=motion_; job_motion_draws_->clear(); if(job_motion_draws2_) job_motion_draws2_->clear();
    r_->zc_join_fn_=[](void *self) { static_cast<SceneryRenderer *>(self)->join(); };
    r_->zc_join_ctx_=this;
    r_->zc_split();
    rec_.fence=rec2_.fence=r_->zc_split_fence_;
    job_out_=true;
    InterlockedIncrement(&job_seq_); WakeByAddressSingle(const_cast<LONG *>(&job_seq_));
    return true;
}
DWORD WINAPI SceneryRenderer::job_main(void *self) {
    auto &s=*static_cast<SceneryRenderer *>(self);
    LONG seen=s.job_done_;
    for(;;) {
        LONG now;
        while((now=s.job_seq_)==seen) WaitOnAddress(&s.job_seq_,&seen,sizeof(LONG),INFINITE);
        if(s.job_quit_) break;
        s.run_job();
        seen=now;
    }
    thread_left(s.job_left_out_);
    return 0;
}
DWORD WINAPI SceneryRenderer::job_main2(void *self) {   // (local zonecull wx19)
    auto &s=*static_cast<SceneryRenderer *>(self);
    LONG seen=0;
    for(;;) {
        LONG now;
        while((now=s.job_seq2_)==seen) WaitOnAddress(&s.job_seq2_,&seen,sizeof(LONG),INFINITE);
        if(s.job_quit_) break;
        s.run_part(1);
        seen=now;
    }
    thread_left(s.job_left_out2_);
    return 0;
}
void SceneryRenderer::run_job() {
    QueryPerformanceCounter(&job_.t0);
    fog_scan(*job_.scene);
    if(job_.split) { InterlockedIncrement(&job_seq2_); WakeByAddressSingle(const_cast<LONG *>(&job_seq2_)); }
    run_part(0);
}
// One part of the job; the part that ends last says the job is done. The occlusion reduction reads the depth of all of it,
// so it goes on the last list.
void SceneryRenderer::run_part(unsigned part) {
    auto &j=job_; ZcRec &rec=part ? rec2_ : rec_; const bool last=part==1 || !j.split; bool complete=false;
    const bool begun=r_->zc_rec_begin(rec);
    if(begun) {
        try { complete=record_pass(*j.scene,j.target,j.vp,j.eye,j.has_light?&j.light:nullptr,j.view,j.p,&rec,part,part ? j.mid : 0,last ? SIZE_MAX : j.mid); }
        catch(const std::bad_alloc &) { complete=false; }   // (no memory left in the 32-bit game: incomplete, not the game's end)
        if(last && complete && j.cull) zc_hiz_record(*r_,*j.depth,j.target.width,j.target.height,j.vp,j.view,j.epoch,&rec,j.depth_state);
        r_->zc_rec_end(rec);
    }
    (part ? j.begun2 : j.begun)=begun; (part ? j.complete2 : j.complete)=complete;
    if(InterlockedDecrement(&job_left_)!=0) return;
    LARGE_INTEGER t1,f; QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f); j.ms=1e3*double(t1.QuadPart-j.t0.QuadPart)/double(f.QuadPart);
    InterlockedExchange(&job_done_,job_seq_); WakeByAddressSingle(const_cast<LONG *>(&job_done_));
}
void SceneryRenderer::end_main() {   // (local zonecull w2d)
    if(job_out_) { end_pending_=true; return; }
    end_now();
}
void SceneryRenderer::join() {
    if(!job_out_) return;
    LARGE_INTEGER t0,t1,f; QueryPerformanceCounter(&t0);
    const LONG want=job_seq_; LONG done; bool waited=false;
    while((done=job_done_)!=want) {
        waited=true;
        if(WaitOnAddress(&job_done_,&done,sizeof(LONG),200) || job_done_==want || WaitForSingleObject(job_thread_,0)!=WAIT_OBJECT_0) continue;
        job_.begun=job_.begun2=job_.complete=job_.complete2=false;   // (the process is ending and took the thread with it)
        job_done_=want;
    }
    QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f); const double ms=1e3*double(t1.QuadPart-t0.QuadPart)/double(f.QuadPart);
    job_out_=false;
    if(end_pending_) { end_pending_=false; end_now(); }   // (local zonecull w2d: the worker has read them)
    auto &j=job_;
    if(!j.split) j.begun2=j.complete2=true;
    r_->zc_attach(j.begun ? rec_.list : nullptr,j.split && j.begun2 ? rec2_.list : nullptr);
    if(j.split) job_motion_draws_->insert(job_motion_draws_->end(),job_motion_draws2_->begin(),job_motion_draws2_->end());
    if(job_motion_ && !job_motion_draws_->empty())   // (before the characters' records, as when drawn on the game thread)
        job_motion_->draws.insert(job_motion_->draws.begin(),job_motion_draws_->begin(),job_motion_draws_->end());
    job_motion_draws_->clear(); job_motion_=nullptr;
    job_last_ok_=j.begun && j.complete && j.begun2 && j.complete2;
    ++w2_worker_; w2_job_ms_+=j.ms; w2_join_ms_+=ms; if(waited) ++w2_waited_;
    if(!job_last_ok_) {
        ++w2_bad_;
        static unsigned said=0;
        if(said<20) { ++said; log("zonecull: w2 a scenery job came back %s (frame %llu): pieces may be missing this frame",j.begun && j.begun2?"incomplete":"not begun",(unsigned long long)r_->frame); }
    }
    if(r_->frame_times) r_->frame_times->w2(1,float(j.a_ms),float(j.ms),float(ms));
}
void SceneryRenderer::w2_log() {
    if(w2_frames_<600 || !zc_summary_due(2)) return;   // (local zonecull n1: a summary at most every 5 minutes)
    const double n=double(w2_frames_),w=w2_worker_?double(w2_worker_):1.0,i=w2_frames_>w2_worker_?double(w2_frames_-w2_worker_):1.0;
    log("zonecull: w2 %llu frames: worker %llu (with the sun %llu), here %llu (switch off %llu, not allowed (eyes, stereo; sun with w2d off) %llu, zone preload %llu, incomplete %llu, after a bad job %llu, other %llu); "
        "bad jobs %llu; game-thread half %.3f ms, worker recording %.3f ms, join wait %.3f ms (%llu waited), recording here %.3f ms; "
        "worker ring waits %llu fails %llu; fence mismatches %llu",
        (unsigned long long)w2_frames_,(unsigned long long)w2_worker_,(unsigned long long)w2_sun_,(unsigned long long)(w2_frames_-w2_worker_),(unsigned long long)w2_off_,
        (unsigned long long)w2_nodefer_,(unsigned long long)w2_report_,(unsigned long long)w2_incomplete_,(unsigned long long)w2_lastbad_,
        (unsigned long long)w2_other_,(unsigned long long)w2_bad_,w2_a_ms_/n,w2_job_ms_/w,w2_join_ms_/w,(unsigned long long)w2_waited_,w2_inline_b_ms_/i,
        (unsigned long long)rec_.waits,(unsigned long long)rec_.fails,(unsigned long long)r_->stats_zc_fence_mismatch);
    w2_frames_=w2_worker_=w2_off_=w2_nodefer_=w2_report_=w2_incomplete_=w2_lastbad_=w2_other_=w2_bad_=w2_waited_=w2_sun_=0;
    w2_job_ms_=w2_join_ms_=w2_a_ms_=w2_inline_b_ms_=0;
}
// Where the piece was last frame: a moving-zone piece from the zone's matrix then (drawn last frame or not); any other
// from what the main view showed of it last frame. Its pose then only when it is the same level of detail (each level
// has its own poses): otherwise the pose now. A piece first shown, or a new level of a still piece: camera motion only.
void SceneryRenderer::record_motion(MotionSink &m,std::vector<MotionDraw> &out,const SceneObject &o,const Draw &draw,const SurfaceBuffer &b,unsigned bias,D3D12_CPU_DESCRIPTOR_HANDLE texture) {
    const XMFLOAT4X4 now_world=blown_world(o);
    const auto &shown=m.piece(o.key,o.generation,draw.asset,draw.pose,now_world);
    const bool same_level=shown.before && shown.before_asset==draw.asset && shown.before_pose<b.positions.size();
    XMFLOAT4X4 before_world; unsigned before_pose=same_level?shown.before_pose:draw.pose;
    if(o.moving && m.moving_still) before_world=now_world;
    else if(o.moving && m.moving_ready) XMStoreFloat4x4(&before_world,XMLoadFloat4x4(&now_world)*XMLoadFloat4x4(&m.moving_step));
    else if(same_level) before_world=shown.before_world;
    else return;
    const bool moved=memcmp(&before_world,&now_world,sizeof now_world)!=0;
    if(!moved && before_pose==draw.pose) return;
    // Leaves and grass: the draw's own cut-out (ps_main): the base map's alpha (the null view, alpha 0, for a bump surface
    // without one), or alpha 1 for a plain surface without a texture, times the vertex alpha.
    const auto &s=draw.asset->surfaces[draw.surface];
    const uint32_t cut=o.alpha_mode!=1 ? 0u : !s.bump && !s.texture ? 2u : 1u;
    out.push_back({b.positions[draw.pose],b.positions[before_pose],b.indices,D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,0,b.count,
        now_world,before_world,moved?MotionScenery:MotionWind,float(bias),&o,cut?b.attributes:D3D12_VERTEX_BUFFER_VIEW{},
        cut==1?texture:D3D12_CPU_DESCRIPTOR_HANDLE{},cut});
}
}
