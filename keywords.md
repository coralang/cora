# Keywords

Cora divides keywords into three categories

## Notable Non-Keywords

### Primitives

primitives are built-in type names and built-in primitive identifiers rather than keywords.

true
null
void
false
u8
i8
u16
i16
u32
i32
u64
i64
f32
f64
f80
f128
isize
usize

## Strict

The following is are list of strict keywords :

if
pub
for
func
else
enum
goto
const
union
match
while
break
using
struct
return
unsafe
import
static
extern
continue

## Weak

in
or
xor
and
not

## Reserved

These keywords aren’t used yet, but they are reserved for future use. They have the
same restrictions as strict keywords. The reasoning behind this is to make current
programs forward compatible with future versions of Cora by forbidding them to use
these keywords.

do
asm
let
mod
try
dyn
self
auto
case
type
test
defer
macro
async
await
yield
final
catch
switch
delete
export
inline
default
comptime
threadlocal
