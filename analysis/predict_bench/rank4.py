exec(open('../rank.py').read().split("if __name__")[0])
o=['today','old_code','hold','change','blend_ideal','asis100','asis150','real100','real150']
table(calm,'CALM mean',order=o); table(~calm,'FAST mean',order=o); table(~calm,'FAST p90',lambda x:np.nanpercentile(x,90),order=o); table(~calm,'FAST max',np.nanmax,order=o)
for f in('real100','real150'): print(f,collections.Counter(P[f]).most_common(3))
