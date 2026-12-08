public class InstanceField {
    public int x = 20;
    public String msg;
    public int z;
    public static void main(String[] args) {
        InstanceField d = new InstanceField();
        System.out.println(d.x);
        d.msg = "hi";
        System.out.println(d.msg);
        System.out.println(d.z);
        d.z = 7;
        System.out.println(d.z);
    }
}