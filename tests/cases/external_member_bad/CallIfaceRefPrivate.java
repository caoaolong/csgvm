interface PrivateIfaceRefFn {
    String apply(AIMethodRefEdgeApi api);
}

class CallIfaceRefPrivate {
    public static void main(String[] args) {
        PrivateIfaceRefFn fn = AIMethodRefEdgeApi::secret;
        System.out.println(fn.apply(new AIMethodRefEdgeImpl()));
    }
}
