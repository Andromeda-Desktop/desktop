use std::time::Instant;
#[global_allocator] static ALLOC:std::alloc::System=std::alloc::System;
const QS:[&[u8];12]=[b"rhdf",b"iyu",b"zpl",b"mcya",b"oeac",b"a",b"x",b"hello",b"!",b"m",b"q",b"bc"];
fn byte(i:usize,f:usize,j:usize)->u8{b'a'+((i*17+f*11+j*13+j*j*3+i/7)%26) as u8}
fn len(i:usize,f:usize)->usize{1+(i*13+f*17)%48}
fn contains(s:&[u8],q:&[u8])->bool{
 if q.len()>s.len(){return false}
 for x in 0..=s.len()-q.len(){let mut y=0;while y<q.len()&&s[x+y]==q[y]{y+=1;}if y==q.len(){return true}}false
}
#[repr(C)]#[derive(Clone,Copy)] struct Span {off:u32,len:u32}
type Owned=[Vec<u8>;6];type Flat=[Span;6];
const _:()=assert!(std::mem::size_of::<Flat>()==48);
fn scan<'a,F:Fn(usize,usize)->&'a [u8]>(n:usize,rounds:usize,field:F)->(u64,u64){
 let(mut hits,mut hash)=(0u64,14695981039346656037u64);
 for _ in 0..rounds{for q in QS{for i in 0..n{let mut s=0usize;for f in 0..6{if contains(field(i,f),q){s+=6-f;}}if s!=0{hits+=1;hash=hash.wrapping_mul(1099511628211)^(((i+1)*131+s) as u64);}}}}(hits,hash)
}
fn main(){
 let a:Vec<String>=std::env::args().collect();assert_eq!(a.len(),4);let mode=&a[1];let n:usize=a[2].parse().unwrap();let rounds:usize=a[3].parse().unwrap();assert!((mode=="aos"||mode=="flat")&&[100,1000,10000].contains(&n)&&(1..=64).contains(&rounds));
 let payload:usize=(0..n).map(|i|(0..6).map(|f|len(i,f)).sum::<usize>()).sum();
 let begin=Instant::now();let mut rows:Vec<Owned>=Vec::new();let mut flat:Vec<Flat>=Vec::new();let mut pool:Vec<u8>=Vec::new();
 if mode=="aos"{rows.reserve_exact(n);for i in 0..n{rows.push(std::array::from_fn(|f|{let l=len(i,f);let mut s=vec![0;l];for j in 0..l{s[j]=byte(i,f,j)}s}));}}
 else{flat.reserve_exact(n);pool.resize(payload,0);let mut at=0;for i in 0..n{flat.push(std::array::from_fn(|f|{let l=len(i,f);let out=Span{off:at as u32,len:l as u32};for j in 0..l{pool[at]=byte(i,f,j);at+=1;}out}));}}
 let built=begin.elapsed().as_nanos();
 let run=|r|if mode=="aos"{scan(n,r,|i,f|rows[i][f].as_slice())}else{scan(n,r,|i,f|{let x=flat[i][f];&pool[x.off as usize..(x.off+x.len) as usize]})};
 let warm=run(1);let start=Instant::now();let res=run(rounds);let elapsed=start.elapsed().as_nanos();let size=if mode=="aos"{std::mem::size_of::<Owned>()}else{std::mem::size_of::<Flat>()};
 println!("rust,{mode},{n},{rounds},{},{},{},{},{built},{elapsed},{size},{payload}",warm.0,warm.1,res.0,res.1);
}
